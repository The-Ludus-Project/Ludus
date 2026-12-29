#include "internal/region_lots.h"

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>

namespace ludus::content::procedural
{
namespace
{
using foundation::Array;
using foundation::BorrowedView;
using foundation::StaticArray;

constexpr uint8 ROAD_THROUGH = 1;
constexpr uint8 ROAD_STREET = 2;
constexpr uint8 ALL_LINKS = REGION_LINK_EAST | REGION_LINK_SOUTH | REGION_LINK_WEST | REGION_LINK_NORTH;

[[nodiscard]] PlanPoint ReadPoint(GenerationByteReader& inoutReader) noexcept
{
    const uint16 x = inoutReader.ReadUInt16();
    return {x, inoutReader.ReadUInt16()};
}

void WritePoint(PlanPoint point, GenerationByteWriter& inoutWriter) noexcept
{
    inoutWriter.WriteUInt16(point.X);
    inoutWriter.WriteUInt16(point.Z);
}

/// The link from one cell to a neighbor, or zero when the cells are not neighbors.
[[nodiscard]] uint8 GetLink(PlanPoint from, PlanPoint to) noexcept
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
        cell.Flags |= ROAD_THROUGH;
        if (i != 0)
        {
            const PlanPoint previous = outRoute.GetLast();
            cell.Links |= GetLink(point, previous);
            inoutCells[static_cast<usize>(previous.Z) * input.Edge + previous.X].Links |= GetLink(previous, point);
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
            cell.Flags |= ROAD_STREET;
            cell.Links |= input.IsStreet(x + 1, z) == true ? REGION_LINK_EAST : uint8{0};
            cell.Links |= input.IsStreet(x, z + 1) == true ? REGION_LINK_SOUTH : uint8{0};
            cell.Links |= input.IsStreet(x - 1, z) == true ? REGION_LINK_WEST : uint8{0};
            cell.Links |= input.IsStreet(x, z - 1) == true ? REGION_LINK_NORTH : uint8{0};
        }
    }
}

[[nodiscard]] bool TryReadLot(GenerationByteReader& inoutReader, uint32 region, RegionLot& outLot) noexcept
{
    outLot.Identity = {region, inoutReader.ReadUInt16(), 0};
    outLot.Identity.Slot = inoutReader.ReadUInt16();
    const uint8 use = inoutReader.ReadUInt8();
    outLot.Use = static_cast<RegionLotUse>(use);
    outLot.Street = inoutReader.ReadUInt16();
    outLot.Frontage = inoutReader.ReadUInt16();
    outLot.Assignment = inoutReader.ReadUInt16();
    outLot.Style = inoutReader.ReadUInt16();
    const usize count = inoutReader.ReadUInt16();
    if (use > static_cast<uint8>(RegionLotUse::Interior) || count == 0 || count > MAX_BUILDING_CELLS ||
        (outLot.Use == RegionLotUse::Buildable) != (outLot.Street != 0) ||
        (outLot.Assignment != 0) != (outLot.Style != 0) || outLot.Cells.TryResize(count) == false)
    {
        return false;
    }
    bool hasIdentity = false;
    for (usize i = 0; i < count; ++i)
    {
        outLot.Cells[i] = ReadPoint(inoutReader);
        hasIdentity = hasIdentity == true || internal::GetRegionSlot(outLot.Cells[i]) == outLot.Identity.Slot;
        if (i != 0 && internal::GetRegionSlot(outLot.Cells[i - 1]) >= internal::GetRegionSlot(outLot.Cells[i]))
        {
            return false;
        }
    }
    return inoutReader.HasFailed() == false && hasIdentity == true;
}

void WriteLot(const RegionLot& lot, GenerationByteWriter& inoutWriter) noexcept
{
    inoutWriter.WriteUInt16(lot.Identity.Span);
    inoutWriter.WriteUInt16(lot.Identity.Slot);
    inoutWriter.WriteUInt8(static_cast<uint8>(lot.Use));
    inoutWriter.WriteUInt16(lot.Street);
    inoutWriter.WriteUInt16(lot.Frontage);
    inoutWriter.WriteUInt16(lot.Assignment);
    inoutWriter.WriteUInt16(lot.Style);
    inoutWriter.WriteUInt16(static_cast<uint16>(lot.Cells.GetSize()));
    for (const PlanPoint cell : lot.Cells)
    {
        WritePoint(cell, inoutWriter);
    }
}

[[nodiscard]] bool TryReadTile(GenerationByteReader& inoutReader, RegionTile& outTile) noexcept
{
    const uint32 schema = inoutReader.ReadUInt32();
    outTile.Region = inoutReader.ReadUInt32();
    outTile.Tile = inoutReader.ReadUInt16();
    const uint16 tileCount = inoutReader.ReadUInt16();
    const uint16 edge = inoutReader.ReadUInt16();
    outTile.CellsPerSide = edge;
    outTile.EntryInterface = inoutReader.ReadUInt16();
    outTile.ExitInterface = inoutReader.ReadUInt16();
    if (schema != REGION_TILE_SCHEMA || outTile.Region == 0 || edge == 0 || outTile.Tile >= tileCount ||
        uint32{tileCount} * edge > MAX_BUILDING_AXIS || (outTile.EntryInterface == 0) != (outTile.Tile == 0) ||
        (outTile.ExitInterface == 0) != (outTile.Tile + 1U == tileCount))
    {
        return false;
    }
    const auto isHome = [&](PlanPoint point) noexcept { return point.X / edge == outTile.Tile && point.Z < edge; };
    const usize routeCount = inoutReader.ReadUInt16();
    if (routeCount == 0 || routeCount * sizeof(uint32) > inoutReader.GetRemainingSize() ||
        outTile.Route.TryResize(routeCount) == false)
    {
        return false;
    }
    for (usize i = 0; i < routeCount; ++i)
    {
        outTile.Route[i] = ReadPoint(inoutReader);
        if (isHome(outTile.Route[i]) == false || (i != 0 && GetLink(outTile.Route[i - 1], outTile.Route[i]) == 0))
        {
            return false;
        }
    }
    if ((outTile.EntryInterface != 0 && outTile.Route.GetFirst().X != outTile.Tile * edge) ||
        (outTile.ExitInterface != 0 && outTile.Route.GetLast().X + 1U != (outTile.Tile + 1U) * edge))
    {
        return false;
    }
    const usize roadCount = inoutReader.ReadUInt16();
    if (roadCount > static_cast<usize>(edge) * edge || outTile.Roads.TryResize(roadCount) == false)
    {
        return false;
    }
    StaticArray<uint8, MAX_BUILDING_CELLS> flags{};
    for (usize i = 0; i < roadCount; ++i)
    {
        RegionRoad& road = outTile.Roads[i];
        road.At = ReadPoint(inoutReader);
        road.Links = inoutReader.ReadUInt8();
        const uint8 kind = inoutReader.ReadUInt8();
        if (isHome(road.At) == false || road.Links > ALL_LINKS || kind == 0 || kind > (ROAD_THROUGH | ROAD_STREET) ||
            (i != 0 && internal::GetRegionSlot(outTile.Roads[i - 1].At) >= internal::GetRegionSlot(road.At)))
        {
            return false;
        }
        road.Identity = {outTile.Region, 0, internal::GetRegionSlot(road.At)};
        road.IsThrough = (kind & ROAD_THROUGH) != 0;
        road.IsStreet = (kind & ROAD_STREET) != 0;
        flags[road.Identity.Slot] = kind;
    }
    for (const PlanPoint point : outTile.Route)
    {
        if ((flags[internal::GetRegionSlot(point)] & ROAD_THROUGH) == 0)
        {
            return false;
        }
    }
    const usize lotCount = inoutReader.ReadUInt8();
    if (lotCount > MAX_REGION_LOTS || outTile.Lots.TryResize(lotCount) == false)
    {
        return false;
    }
    for (usize i = 0; i < lotCount; ++i)
    {
        RegionLot& lot = outTile.Lots[i];
        if (TryReadLot(inoutReader, outTile.Region, lot) == false ||
            isHome({static_cast<uint16>(lot.Identity.Slot % MAX_BUILDING_AXIS),
                    static_cast<uint16>(lot.Identity.Slot / MAX_BUILDING_AXIS)}) == false ||
            (i != 0 && outTile.Lots[i - 1].Identity.Slot >= lot.Identity.Slot))
        {
            return false;
        }
        for (const PlanPoint cell : lot.Cells)
        {
            if (cell.X >= tileCount * edge || cell.Z >= edge)
            {
                return false;
            }
        }
    }
    return inoutReader.IsAtEnd();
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
    outProduct.WriteUInt32(REGION_TILE_SCHEMA);
    outProduct.WriteUInt32(input.Region);
    outProduct.WriteUInt16(input.Tile);
    outProduct.WriteUInt16(input.TileCount);
    outProduct.WriteUInt16(input.Edge);
    outProduct.WriteUInt16(input.Tile == 0 ? uint16{0} : input.Entries[entry]);
    outProduct.WriteUInt16(input.Tile + 1U == input.TileCount ? uint16{0} : input.Exits[exit]);
    outProduct.WriteUInt16(static_cast<uint16>(route.GetSize()));
    for (const PlanPoint point : route)
    {
        WritePoint({static_cast<uint16>(origin + point.X), point.Z}, outProduct);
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
            WritePoint({static_cast<uint16>(origin + i % input.Edge), static_cast<uint16>(i / input.Edge)}, outProduct);
            outProduct.WriteUInt8(cells[i].Links);
            outProduct.WriteUInt8(cells[i].Flags);
        }
    }
    uint8 homed = 0;
    const auto isHomed = [&](const RegionLot& lot) noexcept {
        return input.IsHome({static_cast<uint16>(lot.Identity.Slot % MAX_BUILDING_AXIS), 0});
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

bool TryDecodeRegionTile(BorrowedView<const uint8> bytes, RegionTile& outTile) noexcept
{
    if (bytes.IsValid() == false || bytes.GetSize() < GENERATION_DIGEST_BYTES)
    {
        return false;
    }
    const usize size = bytes.GetSize() - GENERATION_DIGEST_BYTES;
    const BorrowedView<const uint8> content{bytes.GetDataOrNull(), size};
    GenerationByteReader trailer({bytes.GetDataOrNull() + size, GENERATION_DIGEST_BYTES});
    RegionTile tile;
    GenerationByteReader reader(content);
    if (trailer.ReadDigest() != ComputeGenerationDigest(content) || TryReadTile(reader, tile) == false)
    {
        return false;
    }
    outTile = foundation::Move(tile);
    return true;
}
} // namespace ludus::content::procedural
