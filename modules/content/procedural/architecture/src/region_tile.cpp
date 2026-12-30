#include "internal/region_lots.h"

#include <ludus/content/plan_format/region_tile_format.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>

namespace ludus::content::procedural
{
namespace
{
using foundation::Array;
using foundation::BorrowedView;
using foundation::StaticArray;

[[nodiscard]] PlanPoint ReadPoint(GenerationByteReader& inoutReader) noexcept
{
    const uint16 x = inoutReader.ReadUInt16();
    return {x, inoutReader.ReadUInt16()};
}

template <typename RecordType>
void WriteRecord(const RecordType& record, GenerationByteWriter& inoutWriter) noexcept
{
    StaticArray<uint8, plan_format::GetRecordBytes<RecordType>()> bytes{};
    (void)plan_format::TryEncodeRecord(record, bytes);
    for (const uint8 byte : bytes)
    {
        inoutWriter.WriteUInt8(byte);
    }
}

struct RoadCell final
{
    uint8 Links = 0;
    uint8 Flags = 0;
};

/// The parameters of a cook stage.
struct CookInput final
{
    uint32 Region = 0;
    uint16 Tile = 0;
    uint16 TileCount = 0;
    uint16 Edge = 0;
    uint16 Street = 0;
    PlanPoint From;
    PlanPoint To;
    RegionInterfaceIds Entries{};
    RegionInterfaceIds Exits{};

    [[nodiscard]] bool IsStreet(int32 x, int32 z) const noexcept
    {
        return Street != 0 && x >= From.X && x <= To.X && z >= From.Z && z <= To.Z;
    }
    [[nodiscard]] bool IsHome(PlanPoint point) const noexcept
    {
        return point.X / Edge == Tile;
    }
};

[[nodiscard]] bool TryReadCookInput(BorrowedView<const uint8> parameters, CookInput& outInput) noexcept
{
    GenerationByteReader reader(parameters);
    outInput.Region = reader.ReadUInt32();
    outInput.Tile = reader.ReadUInt16();
    outInput.TileCount = reader.ReadUInt16();
    outInput.Edge = reader.ReadUInt16();
    outInput.Street = reader.ReadUInt16();
    outInput.From = ReadPoint(reader);
    outInput.To = ReadPoint(reader);
    for (uint16& id : outInput.Entries)
    {
        id = reader.ReadUInt16();
    }
    for (uint16& id : outInput.Exits)
    {
        id = reader.ReadUInt16();
    }
    return reader.IsAtEnd() == true && outInput.Edge != 0 && outInput.Tile < outInput.TileCount &&
           uint32{outInput.TileCount} * outInput.Edge <= MAX_BUILDING_AXIS;
}

// Reads the route, which is relative to the tile, and joins the road cells it visits.
[[nodiscard]] GenerationStatus JoinRoute(const CookInput& input,
                                         BorrowedView<const uint8> product,
                                         Array<RoadCell>& inoutCells,
                                         Array<PlanPoint>& outRoute) noexcept
{
    GenerationByteReader reader(product);
    const uint16 count = reader.ReadUInt16();
    for (uint16 i = 0; i < count; ++i)
    {
        const PlanPoint point = ReadPoint(reader);
        if (reader.HasFailed() == true || point.X >= input.Edge || point.Z >= input.Edge)
        {
            return GenerationStatus::InvalidInput;
        }
        RoadCell& cell = inoutCells[static_cast<usize>(point.Z) * input.Edge + point.X];
        cell.Flags |= plan_format::REGION_ROAD_THROUGH;
        if (i != 0)
        {
            const PlanPoint previous = outRoute.GetLast();
            cell.Links |= plan_format::GetRegionLink(point, previous);
            inoutCells[static_cast<usize>(previous.Z) * input.Edge + previous.X].Links |=
                plan_format::GetRegionLink(previous, point);
        }
        else if (input.Tile != 0)
        {
            cell.Links |= REGION_LINK_WEST;
        }
        if (i + 1U == count && input.Tile + 1U != input.TileCount)
        {
            cell.Links |= REGION_LINK_EAST;
        }
        if (outRoute.TryAdd(point) == false)
        {
            return GenerationStatus::OutOfMemory;
        }
    }
    (void)reader.ReadUInt32();
    return reader.IsAtEnd() == true && count != 0 ? GenerationStatus::Success : GenerationStatus::InvalidInput;
}

void JoinStreet(const CookInput& input, Array<RoadCell>& inoutCells) noexcept
{
    const int32 origin = input.Tile * input.Edge;
    for (int32 z = 0; z < input.Edge; ++z)
    {
        for (int32 column = 0; column < input.Edge; ++column)
        {
            const int32 x = origin + column;
            if (input.IsStreet(x, z) == false)
            {
                continue;
            }
            RoadCell& cell = inoutCells[static_cast<usize>(z) * input.Edge + static_cast<usize>(column)];
            cell.Flags |= plan_format::REGION_ROAD_STREET;
            cell.Links |= input.IsStreet(x + 1, z) == true ? REGION_LINK_EAST : uint8{0};
            cell.Links |= input.IsStreet(x, z + 1) == true ? REGION_LINK_SOUTH : uint8{0};
            cell.Links |= input.IsStreet(x - 1, z) == true ? REGION_LINK_WEST : uint8{0};
            cell.Links |= input.IsStreet(x, z - 1) == true ? REGION_LINK_NORTH : uint8{0};
        }
    }
}

void WriteLot(const RegionLot& lot, GenerationByteWriter& inoutWriter) noexcept
{
    WriteRecord(
        plan_format::RegionLotRecord
        {
            .Block = lot.Identity.Block,
            .Slot = lot.Identity.Slot,
            .Use = static_cast<uint8>(lot.Use),
            .Street = lot.Street,
            .Frontage = lot.Frontage,
            .Assignment = lot.Assignment,
            .Style = lot.Style,
            .CellCount = static_cast<uint16>(lot.Cells.GetSize()),
        },
        inoutWriter);
    for (const PlanPoint cell : lot.Cells)
    {
        WriteRecord(plan_format::RegionCellRecord{cell}, inoutWriter);
    }
}
} // namespace

GenerationStatus internal::CookRegionTile(BorrowedView<const uint8> parameters,
                                          GenerationInputProducts inputs,
                                          GenerationByteWriter& outProduct) noexcept
{
    constexpr usize INPUTS = 4;
    CookInput input;
    if (inputs.GetSize() != INPUTS || TryReadCookInput(parameters, input) == false)
    {
        return GenerationStatus::InvalidInput;
    }
    const BorrowedView<const uint8> routeProduct = inputs[1];
    const BorrowedView<const uint8> lotProduct = inputs[2];
    const BorrowedView<const uint8> assignmentProduct = inputs[INPUTS - 1];
    GenerationByteReader ports(inputs[0]);
    const usize entry = ports.ReadUInt8();
    const usize exit = ports.ReadUInt8();
    Array<RoadCell> cells;
    Array<PlanPoint> route;
    RegionPlan plan;
    if (ports.IsAtEnd() == false || entry >= MAX_REGION_INTERFACES || exit >= MAX_REGION_INTERFACES)
    {
        return GenerationStatus::InvalidInput;
    }
    if (cells.TryResize(static_cast<usize>(input.Edge) * input.Edge) == false)
    {
        return GenerationStatus::OutOfMemory;
    }
    const GenerationStatus status = JoinRoute(input, routeProduct, cells, route);
    if (status != GenerationStatus::Success)
    {
        return status;
    }
    JoinStreet(input, cells);
    if (TryReadRegionLots(lotProduct, plan) == false || TryReadRegionResolutions(assignmentProduct, plan) == false ||
        plan.Failure != RegionFailure::None)
    {
        return GenerationStatus::InvalidInput;
    }

    const uint16 origin = static_cast<uint16>(input.Tile * input.Edge);
    WriteRecord(
        plan_format::RegionTileHeader
        {
            .Schema = plan_format::REGION_TILE_SCHEMA,
            .Region = input.Region,
            .Tile = input.Tile,
            .TileCount = input.TileCount,
            .CellsPerSide = input.Edge,
            .EntryInterface = input.Tile == 0 ? uint16{0} : input.Entries[entry],
            .ExitInterface = input.Tile + 1U == input.TileCount ? uint16{0} : input.Exits[exit],
        },
        outProduct);
    outProduct.WriteUInt16(static_cast<uint16>(route.GetSize()));
    for (const PlanPoint point : route)
    {
        WriteRecord(plan_format::RegionCellRecord{{static_cast<uint16>(origin + point.X), point.Z}}, outProduct);
    }
    uint16 roads = 0;
    for (const RoadCell& cell : cells)
    {
        roads = static_cast<uint16>(roads + (cell.Flags != 0 ? 1 : 0));
    }
    outProduct.WriteUInt16(roads);
    for (usize i = 0; i < cells.GetSize(); ++i)
    {
        if (cells[i].Flags != 0)
        {
            const PlanPoint at{static_cast<uint16>(origin + i % input.Edge), static_cast<uint16>(i / input.Edge)};
            WriteRecord(plan_format::RegionRoadRecord{at, cells[i].Links, cells[i].Flags}, outProduct);
        }
    }
    uint8 homed = 0;
    const auto isHomed = [&](const RegionLot& lot) noexcept {
        return input.IsHome(plan_format::GetPlanPoint(lot.Identity.Slot));
    };
    for (const RegionLot& lot : plan.Lots)
    {
        homed = static_cast<uint8>(homed + (isHomed(lot) == true ? 1 : 0));
    }
    outProduct.WriteUInt8(homed);
    for (const RegionLot& lot : plan.Lots)
    {
        if (isHomed(lot) == true)
        {
            WriteLot(lot, outProduct);
        }
    }
    outProduct.WriteDigest(outProduct.ComputeDigest());
    return outProduct.HasFailed() == true ? GenerationStatus::OutOfMemory : GenerationStatus::Success;
}
} // namespace ludus::content::procedural
