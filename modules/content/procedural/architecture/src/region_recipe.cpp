#include "internal/region_recipe.h"

#include "internal/region_lots.h"

#include <ludus/content/procedural/core/generation_bytes.h>

namespace ludus::content::procedural::internal
{
namespace
{
using foundation::Array;
using foundation::BorrowedView;
using foundation::StaticArray;

constexpr uint8 REGION_CELL_OBSTACLE = 8;

/// The region's cells and their flags.
struct Grid final
{
    uint16 Width = 0;
    uint16 Depth = 0;
    Array<uint8> Cells;

    [[nodiscard]] bool Contains(PlanPoint point) const noexcept
    {
        return point.X < Width && point.Z < Depth;
    }
    [[nodiscard]] bool Contains(PlanArea area) const noexcept
    {
        return area.Width != 0 && area.Depth != 0 && uint32{area.Start.X} + area.Width <= Width &&
               uint32{area.Start.Z} + area.Depth <= Depth;
    }
    [[nodiscard]] uint8& Get(uint32 x, uint32 z) noexcept
    {
        return Cells[static_cast<usize>(z) * Width + x];
    }
    /// Mark areas whose cells must already have `required` and none of `excluded`.
    // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the flag, then its conditions.
    [[nodiscard]] bool TryMark(BorrowedView<const PlanArea> areas, uint8 flag, uint8 required, uint8 excluded) noexcept
    {
        for (const PlanArea& area : areas)
        {
            if (Contains(area) == false)
            {
                return false;
            }
            for (uint32 z = area.Start.Z; z < uint32{area.Start.Z} + area.Depth; ++z)
            {
                for (uint32 x = area.Start.X; x < uint32{area.Start.X} + area.Width; ++x)
                {
                    uint8& cell = Get(x, z);
                    if ((cell & required) != required || (cell & excluded) != 0)
                    {
                        return false;
                    }
                    cell = static_cast<uint8>(cell | flag);
                }
            }
        }
        return true;
    }
};

void WritePoint(PlanPoint point, GenerationByteWriter& inoutWriter) noexcept
{
    inoutWriter.WriteUInt16(point.X);
    inoutWriter.WriteUInt16(point.Z);
}

/// Whether every ID is nonzero and used once.
template <typename Item>
[[nodiscard]] bool HasUniqueIds(BorrowedView<const Item> items) noexcept
{
    for (usize i = 0; i < items.GetSize(); ++i)
    {
        if (items[i].Id == 0)
        {
            return false;
        }
        for (usize j = 0; j < i; ++j)
        {
            if (items[i].Id == items[j].Id)
            {
                return false;
            }
        }
    }
    return true;
}

[[nodiscard]] GenerationStatus CheckLayout(const RegionInput& input) noexcept
{
    if (input.Region == 0 || input.TileCount == 0 || input.CellsPerSide == 0 || input.SearchBudget == 0 ||
        input.MaximumClimb > MAX_REGION_CLIMB || input.ClimbCost > MAX_REGION_CLIMB ||
        input.Obstacles.IsValid() == false || input.Interfaces.IsValid() == false || input.Stops.IsValid() == false ||
        input.Block.IsValid() == false || input.Interiors.IsValid() == false || input.ManualLots.IsValid() == false ||
        input.Anchors.IsValid() == false || input.Assignments.IsValid() == false)
    {
        return GenerationStatus::InvalidInput;
    }
    if (input.TileCount > MAX_REGION_TILES || uint32{input.TileCount} * input.CellsPerSide > MAX_BUILDING_AXIS ||
        input.Obstacles.GetSize() > MAX_BUILDING_CELLS || input.Block.GetSize() > MAX_BUILDING_CELLS ||
        input.Interiors.GetSize() > MAX_BUILDING_CELLS ||
        input.Interfaces.GetSize() > MAX_REGION_TILES * MAX_REGION_INTERFACES ||
        input.Stops.GetSize() > MAX_REGION_TILES || input.ManualLots.GetSize() > MAX_REGION_LOTS ||
        input.Anchors.GetSize() > MAX_REGION_ASSIGNMENTS || input.Assignments.GetSize() > MAX_REGION_ASSIGNMENTS)
    {
        return GenerationStatus::CapacityExceeded;
    }
    for (usize i = 0; i < input.TileCount; ++i)
    {
        terrain::TerrainSampleAddress origin;
        if (terrain::TryGetTerrainTileOrigin(GetExpectedTile(input, i).Address, input.CellsPerSide, origin) !=
            terrain::TerrainTileStatus::Success)
        {
            return GenerationStatus::InvalidInput;
        }
    }
    return GenerationStatus::Success;
}

[[nodiscard]] GenerationStatus MarkCells(const RegionInput& input, Grid& inoutGrid) noexcept
{
    const RegionStreet& street = input.Street;
    if (street.Id == 0)
    {
        const bool isEmpty = input.Block.IsEmpty() == true && input.Interiors.IsEmpty() == true &&
                             input.ManualLots.IsEmpty() == true && input.Anchors.IsEmpty() == true &&
                             input.Assignments.IsEmpty() == true;
        return isEmpty == true && inoutGrid.TryMark(input.Obstacles, REGION_CELL_OBSTACLE, 0, 0) == true
                   ? GenerationStatus::Success
                   : GenerationStatus::InvalidInput;
    }
    const PlanPoint from = street.From;
    const PlanPoint to = street.To;
    if (inoutGrid.Contains(from) == false || inoutGrid.Contains(to) == false || (from.X != to.X && from.Z != to.Z) ||
        input.Rule.Block == 0 || input.Rule.MinimumFrontage == 0 || input.Rule.MaximumDepth == 0 ||
        input.Block.IsEmpty() == true)
    {
        return GenerationStatus::InvalidInput;
    }
    const PlanPoint start{from.X < to.X ? from.X : to.X, from.Z < to.Z ? from.Z : to.Z};
    const PlanArea area{start,
                        static_cast<uint16>(from.X + to.X - 2 * start.X + 1),
                        static_cast<uint16>(from.Z + to.Z - 2 * start.Z + 1)};
    const bool isMarked = inoutGrid.TryMark({&area, 1}, REGION_CELL_STREET, 0, 0) == true &&
                          inoutGrid.TryMark(input.Block, REGION_CELL_BLOCK, 0, REGION_CELL_STREET) == true &&
                          inoutGrid.TryMark(input.Interiors, REGION_CELL_INTERIOR, REGION_CELL_BLOCK, 0) == true &&
                          inoutGrid.TryMark(input.Obstacles, REGION_CELL_OBSTACLE, 0, REGION_CELL_STREET) == true;
    return isMarked == true ? GenerationStatus::Success : GenerationStatus::InvalidInput;
}

/// Interfaces of one boundary in ascending order of ID, reduced to the locked one if there is one.
struct Boundary final
{
    StaticArray<RegionInterface, MAX_REGION_INTERFACES> Interfaces{};
    usize Count = 0;
};

[[nodiscard]] GenerationStatus CollectBoundaries(const RegionInput& input,
                                                 StaticArray<Boundary, MAX_REGION_TILES>& outBoundaries) noexcept
{
    if (HasUniqueIds(input.Interfaces) == false)
    {
        return GenerationStatus::InvalidInput;
    }
    StaticArray<bool, MAX_REGION_TILES> isLocked{};
    for (const RegionInterface& interface : input.Interfaces)
    {
        if (interface.Boundary + 1U >= input.TileCount || interface.Row >= input.CellsPerSide)
        {
            return GenerationStatus::InvalidInput;
        }
        Boundary& boundary = outBoundaries[interface.Boundary];
        for (usize i = 0; i < boundary.Count; ++i)
        {
            if (boundary.Interfaces[i].Row == interface.Row)
            {
                return GenerationStatus::InvalidInput;
            }
        }
        if (interface.IsLocked == true && isLocked[interface.Boundary] == true)
        {
            return GenerationStatus::InvalidInput;
        }
        isLocked[interface.Boundary] = isLocked[interface.Boundary] == true || interface.IsLocked == true;
        if (boundary.Count == MAX_REGION_INTERFACES)
        {
            return GenerationStatus::CapacityExceeded;
        }
        usize position = boundary.Count++;
        for (; position != 0 && boundary.Interfaces[position - 1].Id > interface.Id; --position)
        {
            boundary.Interfaces[position] = boundary.Interfaces[position - 1];
        }
        boundary.Interfaces[position] = interface;
    }
    for (usize i = 0; i + 1 < input.TileCount; ++i)
    {
        Boundary& boundary = outBoundaries[i];
        if (boundary.Count == 0)
        {
            return GenerationStatus::InvalidInput;
        }
        for (usize j = 0; j < boundary.Count && isLocked[i] == true; ++j)
        {
            if (boundary.Interfaces[j].IsLocked == true)
            {
                boundary.Interfaces[0] = boundary.Interfaces[j];
                boundary.Count = 1;
            }
        }
    }
    return GenerationStatus::Success;
}

[[nodiscard]] bool TryKeep(const GenerationByteWriter& writer, Array<Array<uint8>>& outParameters) noexcept
{
    return writer.HasFailed() == false && outParameters.TryAddInPlace() != nullptr &&
           outParameters.GetLast().TryAddRange(writer.GetBytes()) == true;
}

[[nodiscard]] GenerationStatus WriteRoad(const RegionInput& input,
                                         const StaticArray<Boundary, MAX_REGION_TILES>& boundaries,
                                         Grid& inoutGrid,
                                         uint16 tile,
                                         GenerationByteWriter& outWriter) noexcept
{
    const uint16 edge = input.CellsPerSide;
    const uint32 origin = uint32{tile} * edge;
    RegionStop stop;
    for (const RegionStop& candidate : input.Stops)
    {
        if (inoutGrid.Contains(candidate.At) == false || (candidate.At.X / edge == tile && stop.Id != 0))
        {
            return GenerationStatus::InvalidInput;
        }
        if (candidate.At.X / edge == tile)
        {
            stop = {candidate.Id, {static_cast<uint16>(candidate.At.X - origin), candidate.At.Z}};
        }
    }
    outWriter.WriteUInt16(edge);
    outWriter.WriteUInt16(input.MaximumClimb);
    outWriter.WriteUInt16(input.ClimbCost);
    outWriter.WriteUInt32(input.SearchBudget);
    const bool isLast = tile + 1U == input.TileCount;
    outWriter.WriteUInt8(isLast == true ? 1 : 0);
    outWriter.WriteUInt16(stop.Id);
    WritePoint(stop.At, outWriter);
    const auto writeEnds = [&](bool isAnchor, PlanPoint anchor, usize boundary, uint16 column) noexcept {
        if (isAnchor == true)
        {
            outWriter.WriteUInt8(1);
            WritePoint({static_cast<uint16>(anchor.X - origin), anchor.Z}, outWriter);
            return;
        }
        outWriter.WriteUInt8(static_cast<uint8>(boundaries[boundary].Count));
        for (usize i = 0; i < boundaries[boundary].Count; ++i)
        {
            WritePoint({column, boundaries[boundary].Interfaces[i].Row}, outWriter);
        }
    };
    writeEnds(tile == 0, input.Start, tile == 0 ? 0 : tile - usize{1}, 0);
    writeEnds(isLast, input.Goal, tile, static_cast<uint16>(edge - 1));
    for (uint32 z = 0; z < edge; ++z)
    {
        for (uint32 x = 0; x < edge; ++x)
        {
            const uint8 closed = REGION_CELL_OBSTACLE | REGION_CELL_BLOCK;
            outWriter.WriteUInt8((inoutGrid.Get(origin + x, z) & closed) != 0 ? 1 : 0);
        }
    }
    return GenerationStatus::Success;
}

void WriteCook(const RegionInput& input,
               const RegionStreet& street,
               const RegionBoundaryIds& interfaces,
               uint16 tile,
               GenerationByteWriter& outWriter) noexcept
{
    outWriter.WriteUInt32(input.Region);
    outWriter.WriteUInt16(tile);
    outWriter.WriteUInt16(input.TileCount);
    outWriter.WriteUInt16(input.CellsPerSide);
    outWriter.WriteUInt16(street.Id);
    WritePoint(street.From, outWriter);
    WritePoint(street.To, outWriter);
    // The outer ends of the strip have no interface.
    for (const uint16 id : tile == 0 ? RegionInterfaceIds{} : interfaces[tile - usize{1}])
    {
        outWriter.WriteUInt16(id);
    }
    for (const uint16 id : interfaces[tile])
    {
        outWriter.WriteUInt16(id);
    }
}

[[nodiscard]] GenerationStatus WriteLots(const RegionInput& input,
                                         const RegionStreet& street,
                                         const Grid& grid,
                                         GenerationByteWriter& outWriter) noexcept
{
    outWriter.WriteUInt16(grid.Width);
    outWriter.WriteUInt16(grid.Depth);
    outWriter.WriteUInt16(street.Id);
    WritePoint(street.From, outWriter);
    WritePoint(street.To, outWriter);
    outWriter.WriteUInt16(input.Rule.Block);
    outWriter.WriteUInt16(input.Rule.MinimumFrontage);
    outWriter.WriteUInt16(input.Rule.MaximumDepth);
    outWriter.WriteUInt8(static_cast<uint8>(input.ManualLots.GetSize()));
    constexpr uint8 FLAGS = REGION_CELL_BLOCK | REGION_CELL_INTERIOR | REGION_CELL_STREET;
    for (const uint8 cell : grid.Cells)
    {
        outWriter.WriteUInt8(cell & FLAGS);
    }
    StaticArray<RegionManualLot, MAX_REGION_LOTS> lots{};
    usize count = 0;
    for (const RegionManualLot& lot : input.ManualLots)
    {
        if (lot.Lot == 0 || grid.Contains(lot.Area) == false)
        {
            return GenerationStatus::InvalidInput;
        }
        usize position = count++;
        for (; position != 0 && (lots[position - 1].Lot > lot.Lot ||
                                 (lots[position - 1].Lot == lot.Lot &&
                                  GetRegionSlot(lots[position - 1].Area.Start) > GetRegionSlot(lot.Area.Start)));
             --position)
        {
            lots[position] = lots[position - 1];
        }
        lots[position] = lot;
    }
    for (usize i = 0; i < count; ++i)
    {
        outWriter.WriteUInt16(lots[i].Lot);
        WritePoint(lots[i].Area.Start, outWriter);
        outWriter.WriteUInt16(lots[i].Area.Width);
        outWriter.WriteUInt16(lots[i].Area.Depth);
    }
    return GenerationStatus::Success;
}

[[nodiscard]] GenerationStatus WriteAssignments(const RegionInput& input,
                                                const RegionStreet& street,
                                                Grid& inoutGrid,
                                                GenerationByteWriter& outWriter) noexcept
{
    if (HasUniqueIds(input.Anchors) == false || HasUniqueIds(input.Assignments) == false)
    {
        return GenerationStatus::InvalidInput;
    }
    for (const RegionAnchor& anchor : input.Anchors)
    {
        if (inoutGrid.Contains(anchor.At) == false ||
            (inoutGrid.Get(anchor.At.X, anchor.At.Z) & REGION_CELL_STREET) == 0)
        {
            return GenerationStatus::InvalidInput;
        }
    }
    StaticArray<const RegionAssignment*, MAX_REGION_ASSIGNMENTS> ordered{};
    usize count = 0;
    for (const RegionAssignment& assignment : input.Assignments)
    {
        usize position = count++;
        for (; position != 0 && ordered[position - 1]->Id > assignment.Id; --position)
        {
            ordered[position] = ordered[position - 1];
        }
        ordered[position] = &assignment;
    }
    WritePoint(street.From, outWriter);
    WritePoint(street.To, outWriter);
    outWriter.WriteUInt8(static_cast<uint8>(count));
    for (usize i = 0; i < count; ++i)
    {
        const RegionAssignment& assignment = *ordered[i];
        const RegionAnchor* anchorOrNull = nullptr;
        for (const RegionAnchor& anchor : input.Anchors)
        {
            if (anchor.Id == assignment.Anchor)
            {
                anchorOrNull = &anchor;
            }
        }
        const bool isExplicit = assignment.Binding == RegionBinding::ExplicitLot;
        if (anchorOrNull == nullptr || assignment.Style == 0 ||
            (isExplicit == false && (assignment.Binding != RegionBinding::Selector || assignment.MinimumFrontage == 0)))
        {
            return GenerationStatus::InvalidInput;
        }
        outWriter.WriteUInt16(assignment.Id);
        outWriter.WriteUInt16(assignment.Anchor);
        WritePoint(anchorOrNull->At, outWriter);
        outWriter.WriteUInt16(assignment.Style);
        // Fields the binding ignores are left out of the key.
        outWriter.WriteUInt8(static_cast<uint8>(assignment.Binding));
        outWriter.WriteUInt16(isExplicit == true ? assignment.Lot : 0);
        outWriter.WriteUInt16(isExplicit == true ? 0 : assignment.Reach);
        outWriter.WriteUInt16(isExplicit == true ? 0 : assignment.MinimumFrontage);
    }
    return GenerationStatus::Success;
}
} // namespace

terrain::TerrainTileDescription GetExpectedTile(const RegionInput& input, usize tile) noexcept
{
    // Wraps past the last address, which TryGetTerrainTileOrigin rejects.
    const uint64 column = static_cast<uint64>(input.FirstTile.X) + tile;
    return
    {
        .Revision = input.TerrainRevision,
        .Address = {static_cast<foundation::int64>(column), input.FirstTile.Z},
        .CellsPerSide = input.CellsPerSide,
    };
}

bool IsExpectedTile(const terrain::TerrainTileDescription& expected,
                    const terrain::TerrainTileDescription& actual) noexcept
{
    return actual.Revision == expected.Revision && actual.CellsPerSide == expected.CellsPerSide;
}

GenerationStatus
TryEncodeRegion(const RegionInput& input, Array<Array<uint8>>& outParameters, RegionBoundaryIds& outInterfaces) noexcept
{
    outParameters.Clear();
    outInterfaces = {};
    GenerationStatus status = CheckLayout(input);
    if (status != GenerationStatus::Success)
    {
        return status;
    }
    Grid grid;
    grid.Width = static_cast<uint16>(input.TileCount * input.CellsPerSide);
    grid.Depth = input.CellsPerSide;
    const uint16 lastColumn = static_cast<uint16>(grid.Width - input.CellsPerSide);
    if (grid.Contains(input.Start) == false || grid.Contains(input.Goal) == false ||
        input.Start.X >= input.CellsPerSide || input.Goal.X < lastColumn || HasUniqueIds(input.Stops) == false)
    {
        return GenerationStatus::InvalidInput;
    }
    if (grid.Cells.TryResize(static_cast<usize>(grid.Width) * grid.Depth) == false)
    {
        return GenerationStatus::OutOfMemory;
    }
    status = MarkCells(input, grid);
    if (status != GenerationStatus::Success)
    {
        return status;
    }
    StaticArray<Boundary, MAX_REGION_TILES> boundaries{};
    status = CollectBoundaries(input, boundaries);
    if (status != GenerationStatus::Success)
    {
        return status;
    }
    for (usize i = 0; i < MAX_REGION_TILES; ++i)
    {
        for (usize j = 0; j < boundaries[i].Count; ++j)
        {
            outInterfaces[i][j] = boundaries[i].Interfaces[j].Id;
        }
    }
    // The street's direction does not matter.
    RegionStreet street;
    if (input.Street.Id != 0)
    {
        const bool isReversed = GetRegionSlot(input.Street.From) > GetRegionSlot(input.Street.To);
        street = {input.Street.Id,
                  isReversed == true ? input.Street.To : input.Street.From,
                  isReversed == true ? input.Street.From : input.Street.To};
    }
    GenerationByteWriter writer;
    for (uint16 tile = 0; tile < input.TileCount; ++tile)
    {
        writer.Clear();
        status = WriteRoad(input, boundaries, grid, tile, writer);
        if (status != GenerationStatus::Success)
        {
            return status;
        }
        if (TryKeep(writer, outParameters) == false)
        {
            return GenerationStatus::OutOfMemory;
        }
    }
    for (uint16 tile = 0; tile < input.TileCount; ++tile)
    {
        writer.Clear();
        WriteCook(input, street, outInterfaces, tile, writer);
        if (TryKeep(writer, outParameters) == false)
        {
            return GenerationStatus::OutOfMemory;
        }
    }
    writer.Clear();
    status = WriteLots(input, street, grid, writer);
    if (status != GenerationStatus::Success)
    {
        return status;
    }
    if (TryKeep(writer, outParameters) == false)
    {
        return GenerationStatus::OutOfMemory;
    }
    writer.Clear();
    status = WriteAssignments(input, street, grid, writer);
    if (status != GenerationStatus::Success)
    {
        return status;
    }
    return TryKeep(writer, outParameters) == true ? GenerationStatus::Success : GenerationStatus::OutOfMemory;
}

bool TryAppendRegionGround(const terrain::TerrainTile& tile, Array<uint8>& inoutParameters) noexcept
{
    GenerationByteReader reader(tile.GetEncodedHeights());
    GenerationByteWriter writer;
    const bool isNarrow = tile.GetDescription().Codec.Encoding == terrain::TerrainHeightEncoding::Unsigned16;
    while (reader.GetRemainingSize() != 0)
    {
        writer.WriteInt32(isNarrow == true ? int32{reader.ReadUInt16()} : reader.ReadInt32());
    }
    return reader.HasFailed() == false && writer.HasFailed() == false &&
           inoutParameters.TryAddRange(writer.GetBytes()) == true;
}

bool AreRegionGroundsJoined(const terrain::TerrainTileDescription& west,
                            BorrowedView<const uint8> westParameters,
                            const terrain::TerrainTileDescription& east,
                            BorrowedView<const uint8> eastParameters,
                            uint16& outRow) noexcept
{
    outRow = 0;
    if (west.SpacingMetres != east.SpacingMetres || west.Codec.Encoding != east.Codec.Encoding ||
        west.Codec.OriginMetres != east.Codec.OriginMetres || west.Codec.QuantumMetres != east.Codec.QuantumMetres)
    {
        return false;
    }
    const usize samples = west.CellsPerSide + usize{1};
    const usize bytes = samples * samples * sizeof(int32);
    LUDUS_ASSERT(westParameters.GetSize() >= bytes && eastParameters.GetSize() >= bytes);
    const uint8* const westHeights = westParameters.GetDataOrNull() + (westParameters.GetSize() - bytes);
    const uint8* const eastHeights = eastParameters.GetDataOrNull() + (eastParameters.GetSize() - bytes);
    for (usize row = 0; row < samples; ++row)
    {
        for (usize byte = 0; byte < sizeof(int32); ++byte)
        {
            const usize first = row * samples * sizeof(int32) + byte;
            if (westHeights[first + (samples - 1) * sizeof(int32)] != eastHeights[first])
            {
                outRow = static_cast<uint16>(row);
                return false;
            }
        }
    }
    return true;
}
} // namespace ludus::content::procedural::internal
