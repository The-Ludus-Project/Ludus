#include "region/crossing.h"

#include <ludus/content/terrain/terrain_fields.h>
#include <ludus/content/terrain/terrain_tile.h>
#include <ludus/foundation/containers/static_array.hpp>

namespace ludus::world_demo::region
{
namespace
{
using foundation::StaticArray;

constexpr usize SAMPLE_AXIS = TILE_EDGE + 1;
constexpr usize SAMPLE_COUNT = SAMPLE_AXIS * SAMPLE_AXIS;
constexpr uint16 MAXIMUM_CLIMB = 1;
constexpr uint16 CLIMB_COST = 4;
// One height code up at the southern bank and at the eastern rise.
constexpr uint32 BANK_ROW = 14;
constexpr uint32 RISE_COLUMN = 20;

// North of the street: a notch at the back of columns 18 and 19 and an arm behind columns 10 to 13.
constexpr StaticArray<PlanArea, Crossing::BLOCK_AREAS> BLOCK_OUTLINE{{
    {{6, 2}, 12, 5},
    {{18, 4}, 2, 3},
    {{20, 2}, 6, 5},
    {{10, 0}, 4, 2},
}};
constexpr PlanArea ARM{{10, 0}, 4, 2};
constexpr StaticArray<RegionStop, TILE_COUNT> STOPS{{{WEST_JUNCTION, WEST_STOP}, {EAST_JUNCTION, EAST_STOP}}};
constexpr RegionStreet FULL_STREET{STREET, {6, STREET_ROW}, {25, STREET_ROW}};
constexpr uint16 SHORT_STREET_END = 23;

constexpr usize CORRECTED_RECTANGLES = 7;
constexpr StaticArray<RegionManualLot, CORRECTED_RECTANGLES> PARTITION{{
    {1, {{6, 2}, 4, 5}},
    {2, {{10, 2}, 4, 5}},
    {3, {{14, 2}, 4, 5}},
    {4, {{20, 2}, 2, 5}},
    {4, {{18, 4}, 2, 3}},
    {5, {{22, 2}, 4, 5}},
    {6, ARM},
}};
constexpr usize FIRST_NOTCHED = 3;
constexpr PlanArea OVER_NOTCH{{18, 2}, 4, 5};
} // namespace

Manifest MakeManifest(const RegionPlan& plan) noexcept
{
    return MakeManifest(plan.Tiles.IsEmpty() == true ? 0 : plan.Tiles[0].Region, plan.Products);
}

bool Crossing::Prepare() noexcept
{
    constexpr terrain::TerrainFieldGrid GRID{ .Columns = SAMPLE_AXIS, .Rows = SAMPLE_AXIS };
    for (uint32 tile = 0; tile < TILE_COUNT; ++tile)
    {
        StaticArray<foundation::float32, SAMPLE_COUNT> heights{};
        for (uint32 row = 0; row < SAMPLE_AXIS; ++row)
        {
            for (uint32 column = 0; column < SAMPLE_AXIS; ++column)
            {
                const int32 climbs = (row >= BANK_ROW ? 1 : 0) + (tile * TILE_EDGE + column >= RISE_COLUMN ? 1 : 0);
                heights[row * SAMPLE_AXIS + column] = static_cast<foundation::float32>(climbs);
            }
        }
        const terrain::TerrainTileDescription description
        {
            .Revision = 1,
            .Address = {static_cast<int32>(tile) - 1, 0},
            .CellsPerSide = TILE_EDGE,
        };
        if (terrain::TryCookTerrainTile(description, GRID, heights, 0, 0, Tiles[tile]) !=
            terrain::TerrainTileStatus::Success)
        {
            return false;
        }
    }
    ObstacleCount = 0;
    Interfaces = {{{NEAR_CROSSING, 0, NEAR_ROW}, {FAR_CROSSING, 0, FAR_ROW}}};
    Anchor = {LANDMARK_ANCHOR, EAST_STOP};
    Assignment =
    {
        .Id = LANDMARK,
        .Anchor = LANDMARK_ANCHOR,
        .Style = LANDMARK_STYLE,
        .Binding = RegionBinding::Selector,
        .Reach = 1,
        .MinimumFrontage = FRONTAGE,
    };
    Input =
    {
        .Region = REGION,
        .FirstTile = {-1, 0},
        .TileCount = TILE_COUNT,
        .CellsPerSide = TILE_EDGE,
        .TerrainRevision = 1,
        .Start = START,
        .Goal = GOAL,
        .Obstacles = {},
        .Interfaces = Interfaces,
        .Stops = STOPS,
        .MaximumClimb = MAXIMUM_CLIMB,
        .ClimbCost = CLIMB_COST,
        .Street = FULL_STREET,
        .Rule = {BLOCK, FRONTAGE, LOT_DEPTH},
        .Block = BLOCK_OUTLINE,
        .Interiors = {&ARM, 1},
        .ManualLots = {},
        .Anchors = {&Anchor, 1},
        .Assignments = {&Assignment, 1},
    };
    return true;
}

void Crossing::Close(PlanArea area) noexcept
{
    LUDUS_ASSERT(ObstacleCount < MAX_OBSTACLES);
    Obstacles[ObstacleCount++] = area;
    Input.Obstacles = {Obstacles.GetData(), ObstacleCount};
}

void Crossing::LockNearCrossing() noexcept
{
    Interfaces[0].IsLocked = true;
}

void Crossing::CloseWestSegment() noexcept
{
    Close({{WEST_STOP.X, STREET_ROW + 2}, 1, 2});
}

void Crossing::SeverWestJunction() noexcept
{
    constexpr uint16 CUT_COLUMN = 5;
    Close({{CUT_COLUMN, STREET_ROW}, 1, TILE_EDGE - STREET_ROW});
}

void Crossing::CloseNearCrossingFromEast() noexcept
{
    Close({{TILE_EDGE, NEAR_ROW - 1}});
    Close({{TILE_EDGE + 1, NEAR_ROW}});
    Close({{TILE_EDGE, NEAR_ROW + 1}});
}

void Crossing::CloseFarCrossingFromWest() noexcept
{
    Close({{TILE_EDGE - 1, FAR_ROW - 1}});
    Close({{TILE_EDGE - 2, FAR_ROW}});
    Close({{TILE_EDGE - 1, FAR_ROW + 1}});
}

void Crossing::ShortenStreet() noexcept
{
    Input.Street.To.X = SHORT_STREET_END;
    // The landmark's junction keeps its place at the street's end.
    Anchor.At = Input.Street.To;
}

void Crossing::SplitByHand(bool isCorrected) noexcept
{
    usize count = 0;
    for (usize i = 0; i < PARTITION.GetSize(); ++i)
    {
        if (isCorrected == false && i == FIRST_NOTCHED)
        {
            ManualLots[count++] = {PARTITION[i].Lot, OVER_NOTCH};
            ++i;
            continue;
        }
        ManualLots[count++] = PARTITION[i];
    }
    Input.ManualLots = {ManualLots.GetData(), count};
}

void Crossing::BindLot(uint16 slot) noexcept
{
    Assignment.Binding = RegionBinding::ExplicitLot;
    Assignment.Lot = slot;
}
} // namespace ludus::world_demo::region
