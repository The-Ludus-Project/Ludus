#pragma once

// An independent account of the crossing fixture: no function here reads the planner's internals. The road oracle
// enumerates every interface and measures each leg by relaxation. The parcel checks count cells and street edges.

#include "region/crossing.h"

#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/containers/static_array.hpp>

namespace ludus::world_demo::region::oracle
{
inline constexpr uint32 UNREACHABLE = ~uint32{0};
inline constexpr uint32 STEP = 16;
inline constexpr uint32 CLIMB = 4;
inline constexpr usize CELLS = static_cast<usize>(TILE_EDGE) * COLUMNS;

/// Rows of the region: B block, A admitted interior, S street, . ground.
inline constexpr foundation::StaticArray<const char*, TILE_EDGE> MAP{{
    "..........AAAA..................",
    "..........AAAA..................",
    "......BBBBBBBBBBBB..BBBBBB......",
    "......BBBBBBBBBBBB..BBBBBB......",
    "......BBBBBBBBBBBBBBBBBBBB......",
    "......BBBBBBBBBBBBBBBBBBBB......",
    "......BBBBBBBBBBBBBBBBBBBB......",
    "......SSSSSSSSSSSSSSSSSSSS......",
    "................................",
    "................................",
    "................................",
    "................................",
    "................................",
    "................................",
    "................................",
    "................................",
}};

struct Grid final
{
    foundation::StaticArray<bool, CELLS> IsClosed{};

    [[nodiscard]] static usize GetIndex(uint32 x, uint32 z) noexcept
    {
        return static_cast<usize>(z) * COLUMNS + x;
    }
    [[nodiscard]] static int32 GetHeight(uint32 x, uint32 z) noexcept
    {
        constexpr uint32 BANK = 14;
        constexpr uint32 RISE = 20;
        return (z >= BANK ? 1 : 0) + (x >= RISE ? 1 : 0);
    }
};

[[nodiscard]] inline Grid MakeGrid(foundation::BorrowedView<const PlanArea> obstacles) noexcept
{
    Grid grid;
    for (uint32 z = 0; z < TILE_EDGE; ++z)
    {
        for (uint32 x = 0; x < COLUMNS; ++x)
        {
            bool isClosed = MAP[z][x] == 'A' || MAP[z][x] == 'B';
            for (const PlanArea& area : obstacles)
            {
                isClosed = isClosed == true || (x >= area.Start.X && x < uint32{area.Start.X} + area.Width &&
                                                z >= area.Start.Z && z < uint32{area.Start.Z} + area.Depth);
            }
            grid.IsClosed[Grid::GetIndex(x, z)] = isClosed;
        }
    }
    return grid;
}

[[nodiscard]] inline uint32 GetStepCost(uint32 x, uint32 z, uint32 nextX, uint32 nextZ) noexcept
{
    const int32 climb = Grid::GetHeight(x, z) - Grid::GetHeight(nextX, nextZ);
    const uint32 height = static_cast<uint32>(climb < 0 ? -climb : climb);
    return height > 1 ? UNREACHABLE : STEP + CLIMB * height;
}

/// Cheapest walk between two cells of one tile, found by relaxing every cell until nothing changes.
[[nodiscard]] inline uint32 MeasureLeg(const Grid& grid, uint32 tile, PlanPoint from, PlanPoint to) noexcept
{
    const uint32 first = tile * TILE_EDGE;
    foundation::StaticArray<uint32, CELLS> costs;
    costs.Fill(UNREACHABLE);
    if (grid.IsClosed[Grid::GetIndex(from.X, from.Z)] == true || grid.IsClosed[Grid::GetIndex(to.X, to.Z)] == true)
    {
        return UNREACHABLE;
    }
    costs[Grid::GetIndex(from.X, from.Z)] = 0;
    bool hasChanged = true;
    while (hasChanged == true)
    {
        hasChanged = false;
        for (uint32 z = 0; z < TILE_EDGE; ++z)
        {
            for (uint32 x = first; x < first + TILE_EDGE; ++x)
            {
                if (grid.IsClosed[Grid::GetIndex(x, z)] == true)
                {
                    continue;
                }
                const auto relax = [&](uint32 otherX, uint32 otherZ) noexcept {
                    const uint32 other = costs[Grid::GetIndex(otherX, otherZ)];
                    const uint32 step = GetStepCost(x, z, otherX, otherZ);
                    if (other != UNREACHABLE && step != UNREACHABLE && other + step < costs[Grid::GetIndex(x, z)])
                    {
                        costs[Grid::GetIndex(x, z)] = other + step;
                        hasChanged = true;
                    }
                };
                if (x > first)
                {
                    relax(x - 1, z);
                }
                if (x + 1 < first + TILE_EDGE)
                {
                    relax(x + 1, z);
                }
                if (z > 0)
                {
                    relax(x, z - 1);
                }
                if (z + 1 < TILE_EDGE)
                {
                    relax(x, z + 1);
                }
            }
        }
    }
    return costs[Grid::GetIndex(to.X, to.Z)];
}

[[nodiscard]] inline uint32 Add(uint32 left, uint32 right) noexcept
{
    return left == UNREACHABLE || right == UNREACHABLE ? UNREACHABLE : left + right;
}

/// Cost of the western part up to one crossing, and of the eastern part after it.
[[nodiscard]] inline uint32 MeasureWest(const Grid& grid, uint16 row) noexcept
{
    const PlanPoint exit{TILE_EDGE - 1, row};
    return Add(Add(MeasureLeg(grid, 0, START, WEST_STOP), MeasureLeg(grid, 0, WEST_STOP, exit)),
               GetStepCost(TILE_EDGE - 1, row, TILE_EDGE, row));
}
[[nodiscard]] inline uint32 MeasureEast(const Grid& grid, uint16 row) noexcept
{
    const PlanPoint entry{TILE_EDGE, row};
    return Add(MeasureLeg(grid, 1, entry, EAST_STOP), MeasureLeg(grid, 1, EAST_STOP, GOAL));
}

struct Choice final
{
    /// Zero when no crossing works for both tiles.
    uint16 Interface = 0;
    uint32 Cost = UNREACHABLE;
    /// Crossings tried and withdrawn by a cook that commits the west's cheapest one first.
    uint32 WestFirstRetries = 0;
    /// Whether the west-first cook ends with the cheapest road.
    bool IsWestFirstCheapest = false;
};

/// Enumerate both crossings.
[[nodiscard]] inline Choice Enumerate(const Grid& grid) noexcept
{
    constexpr foundation::StaticArray<uint16, 2> ROWS{{NEAR_ROW, FAR_ROW}};
    foundation::StaticArray<uint32, 2> west{};
    foundation::StaticArray<uint32, 2> totals{};
    Choice choice;
    for (usize i = 0; i < ROWS.GetSize(); ++i)
    {
        west[i] = MeasureWest(grid, ROWS[i]);
        totals[i] = Add(west[i], MeasureEast(grid, ROWS[i]));
        if (totals[i] < choice.Cost)
        {
            choice.Interface = static_cast<uint16>(NEAR_CROSSING + i);
            choice.Cost = totals[i];
        }
    }
    const usize first = west[1] < west[0] ? 1 : 0;
    const usize second = 1 - first;
    if (west[first] != UNREACHABLE && totals[first] == UNREACHABLE)
    {
        ++choice.WestFirstRetries;
        choice.WestFirstRetries += west[second] != UNREACHABLE && totals[second] == UNREACHABLE ? 1 : 0;
        choice.IsWestFirstCheapest = totals[second] != UNREACHABLE;
    }
    else
    {
        choice.IsWestFirstCheapest = totals[first] != UNREACHABLE && totals[first] == choice.Cost;
    }
    return choice;
}

/// Cell edges shared with the authored street that ends at a column.
[[nodiscard]] inline uint32 CountStreetEdges(const RegionLot& lot, uint16 streetEnd) noexcept
{
    const auto isStreet = [&](int32 x, int32 z) noexcept {
        constexpr int32 STREET_START = 6;
        return z == STREET_ROW && x >= STREET_START && x <= streetEnd;
    };
    uint32 edges = 0;
    for (const PlanPoint cell : lot.Cells)
    {
        edges += isStreet(cell.X, cell.Z + 1) == true ? 1 : 0;
        edges += isStreet(cell.X, cell.Z - 1) == true ? 1 : 0;
        edges += isStreet(cell.X + 1, cell.Z) == true ? 1 : 0;
        edges += isStreet(cell.X - 1, cell.Z) == true ? 1 : 0;
    }
    return edges;
}

/// Whether the parcels cover the block once, buildable ones front the street and interiors stay inside the arm.
// NOLINTBEGIN(bugprone-easily-swappable-parameters): the rule, then the street.
[[nodiscard]] inline bool
IsPartition(foundation::BorrowedView<const RegionLot* const> lots, uint32 frontage, uint16 streetEnd) noexcept
// NOLINTEND(bugprone-easily-swappable-parameters)
{
    foundation::StaticArray<uint32, CELLS> uses{};
    for (const RegionLot* const lot : lots)
    {
        const bool isBuildable = lot->Use == RegionLotUse::Buildable;
        const uint32 edges = CountStreetEdges(*lot, streetEnd);
        if (edges != lot->Frontage || (isBuildable == true && edges < frontage) || lot->Cells.IsEmpty() == true)
        {
            return false;
        }
        for (const PlanPoint cell : lot->Cells)
        {
            const char mark = MAP[cell.Z][cell.X];
            if ((mark != 'A' && mark != 'B') || (isBuildable == false && mark != 'A'))
            {
                return false;
            }
            ++uses[Grid::GetIndex(cell.X, cell.Z)];
        }
    }
    for (uint32 z = 0; z < TILE_EDGE; ++z)
    {
        for (uint32 x = 0; x < COLUMNS; ++x)
        {
            const bool isBlock = MAP[z][x] == 'A' || MAP[z][x] == 'B';
            if (uses[Grid::GetIndex(x, z)] != (isBlock == true ? 1U : 0U))
            {
                return false;
            }
        }
    }
    return true;
}
} // namespace ludus::world_demo::region::oracle
