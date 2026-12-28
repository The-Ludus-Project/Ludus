#include "building/courtyard.h"

#include <ludus/content/terrain/terrain_fields.h>
#include <ludus/content/terrain/terrain_tile.h>
#include <ludus/foundation/containers/static_array.hpp>

namespace ludus::world_demo::building
{
namespace
{
constexpr usize SAMPLE_AXIS = TILE_EDGE + 1;
constexpr usize SAMPLE_COUNT = SAMPLE_AXIS * SAMPLE_AXIS;
constexpr uint64 DEFAULT_SEED = 17;
constexpr uint16 WALK_LENGTH = 21;
constexpr foundation::StaticArray<PlanPoint, WALK_LENGTH> WALK{{
    START,  {7, 1},  {8, 1}, {9, 1}, {10, 1}, {10, 2}, {10, 3}, {10, 4},     {10, 5},    {10, 6}, {9, 6},
    {8, 6}, CONTROL, {8, 6}, {9, 6}, {10, 6}, {11, 6}, {12, 6}, BEFORE_GATE, AFTER_GATE, GOAL,
}};
constexpr foundation::StaticArray<RoomRelation, 2> PROGRAM{{{HALL, WEST, true}, {HALL, SOUTH, false}}};
constexpr PlanArea COURT{{6, 3}, 4, 3};

uint16 FindRoom(const foundation::StaticArray<RoomEnvelope, ROOM_COUNT>& rooms, PlanPoint point) noexcept
{
    for (const RoomEnvelope& room : rooms)
    {
        const PlanArea area = room.Area;
        if (point.X >= area.Start.X && point.X < area.Start.X + area.Width && point.Z >= area.Start.Z &&
            point.Z < area.Start.Z + area.Depth)
        {
            return room.Room;
        }
    }
    return 0;
}
} // namespace

// Thanks to Paul Merrell, "Example-Based Model Synthesis", I3D 2007, pp. 105–112,
// https://paulmerrell.org/wp-content/uploads/2021/06/model_synthesis.pdf.
// Use observed directed neighbors as a filter on fixed ports. Global routes are checked separately.
void Courtyard::ApplyExample(bool hasSouthLinks) noexcept
{
    usize count = 0;
    for (const PlanDoor& port : DOORS)
    {
        const uint16 from = FindRoom(Rooms, port.From);
        const uint16 to = FindRoom(Rooms, port.To);
        for (const PlanDoor& example : DOORS)
        {
            const uint16 target = FindRoom(ROOMS, example.To);
            if (hasSouthLinks == false && target == SOUTH)
            {
                continue;
            }
            if (from == FindRoom(ROOMS, example.From) && to == target &&
                (port.From.X < port.To.X) == (example.From.X < example.To.X))
            {
                Doors[count++] = port;
                break;
            }
        }
    }
    Input.Doors = {Doors.GetData(), count};
}

void Courtyard::MoveLoopPorts() noexcept
{
    constexpr foundation::StaticArray<usize, 2> PORTS{{2, 4}};
    constexpr uint16 MISALIGNED_COLUMN = 9;
    for (const usize index : PORTS)
    {
        Doors[index].From.X = MISALIGNED_COLUMN;
        Doors[index].To.X = MISALIGNED_COLUMN;
        Doors[index].Clearance.Start.X = MISALIGNED_COLUMN;
    }
}

void Courtyard::AddShortcut() noexcept
{
    constexpr usize WEST_STRIP = 3;
    constexpr PlanArea NARROW_STRIP{{2, 5}, 4, 1};
    constexpr RoomEnvelope ARM{SOUTH, {{0, 3}, 2, 3}, STONE};
    constexpr PlanDoor SHORTCUT{17, {1, 2}, {1, 3}, {{1, 2}, 1, 2}};
    for (usize i = 0; i < ROOM_COUNT; ++i)
    {
        ShortcutRooms[i] = Rooms[i];
    }
    for (usize i = 0; i < DOOR_COUNT; ++i)
    {
        ShortcutDoors[i] = Doors[i];
    }
    ShortcutRooms[WEST_STRIP].Area = NARROW_STRIP;
    ShortcutRooms.GetLast() = ARM;
    ShortcutDoors.GetLast() = SHORTCUT;
    Input.Rooms = ShortcutRooms;
    Input.Doors = ShortcutDoors;
}

bool Courtyard::Prepare(bool shouldReverse, bool hasBadSeam) noexcept
{
    constexpr terrain::TerrainFieldGrid GRID{ .Columns = SAMPLE_AXIS, .Rows = SAMPLE_AXIS };
    for (usize i = 0; i < Tiles.GetSize(); ++i)
    {
        const bool isWest = (i == 0) != shouldReverse;
        foundation::StaticArray<foundation::float32, SAMPLE_COUNT> heights{};
        if (isWest == false && hasBadSeam == true)
        {
            heights[0] = 1;
        }
        const terrain::TerrainTileDescription page
        {
            .Revision = 1,
            .Address = {isWest == true ? -1 : 0, 0},
            .CellsPerSide = TILE_EDGE,
        };
        if (terrain::TryCookTerrainTile(page, GRID, heights, 0, 0, Tiles[i]) != terrain::TerrainTileStatus::Success)
        {
            return false;
        }
    }
    Input =
    {
        .Building = BUILDING,
        .Seed = DEFAULT_SEED,
        .OriginX = -TILE_EDGE,
        .Width = COLUMNS,
        .Depth = ROWS,
        .Tiles = Tiles,
        .Rooms = Rooms,
        .Exclusions = {&COURT, 1},
        .Obstacles = {},
        .Context = {},
        .Doors = Doors,
        .Relations = PROGRAM,
        .Start = START,
        .Goal = GOAL,
        .Sketch = WALK,
        .Action = {SWITCH, GATE, CONTROL, 1, true},
        .Facade = {FRONT, ENTRANCE, MINIMUM, MINIMUM, WINDOW, WINDOW, SELECTED, SILL, SCREEN, WALL},
    };
    return true;
}
} // namespace ludus::world_demo::building
