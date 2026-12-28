#pragma once

#include <ludus/content/procedural/architecture/building_plan.h>
#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/static_array.hpp>

namespace ludus::world_demo::building
{
using namespace content::procedural;
namespace terrain = content::terrain;
inline constexpr uint16 TILE_EDGE = 8;
inline constexpr uint16 COLUMNS = TILE_EDGE * 2;
inline constexpr uint16 ROWS = TILE_EDGE;
inline constexpr usize ROOM_COUNT = 7;
inline constexpr usize DOOR_COUNT = 6;
inline constexpr uint16 ENTRANCE = 11;
inline constexpr uint16 SIDE = 12;
inline constexpr uint16 GATE = 16;
inline constexpr uint16 SWITCH = 21;
inline constexpr uint32 BUILDING = 1204;
inline constexpr uint16 FRONT = 30;
inline constexpr uint64 ALTERNATE_SEED = 23;
inline constexpr uint16 EDITED_WINDOW = 60;
inline constexpr uint16 WINDOW = 40;
inline constexpr uint16 SCREEN = 41;
inline constexpr uint16 WALL = 42;
inline constexpr uint16 MINIMUM = 3;
inline constexpr uint16 SILL = 90;
inline constexpr uint32 SELECTED = 0b0110;
inline constexpr PlanPoint START{7, 0};
inline constexpr PlanPoint GOAL{15, 6};
inline constexpr PlanPoint CONTROL{7, 6};
inline constexpr PlanPoint BEFORE_GATE{13, 6};
inline constexpr PlanPoint AFTER_GATE{14, 6};
inline constexpr PlanArea OBSTRUCTION{{8, 1}};
inline constexpr PlanArea NEIGHBOR{{0, 1}, 5, 1};
inline constexpr uint16 EXIT_ROOM = 6;
inline constexpr uint16 HALL = 2;
inline constexpr uint16 WEST = 3;
inline constexpr uint16 EAST = 4;
inline constexpr uint16 SOUTH = 5;
inline constexpr uint16 APRON = 1;
inline constexpr uint16 STONE = 50;
inline constexpr uint16 TIMBER = 51;

inline constexpr foundation::StaticArray<RoomEnvelope, ROOM_COUNT> ROOMS{{
    {APRON, {{7, 0}, 2, 1}, STONE},
    {HALL, {{0, 1}, 16, 2}, STONE, TIMBER},
    {WEST, {{2, 3}, 4, 2}, STONE, TIMBER},
    {WEST, {{0, 5}, 6, 1}, STONE, TIMBER},
    {EAST, {{10, 3}, 6, 3}, STONE, TIMBER},
    {SOUTH, {{0, 6}, 14, 2}, STONE, TIMBER},
    {EXIT_ROOM, {{14, 6}, 2, 2}, STONE},
}};
inline constexpr foundation::StaticArray<PlanDoor, DOOR_COUNT> DOORS{{
    {ENTRANCE, START, {7, 1}, {{7, 0}, 2, 2}},
    {SIDE, {5, 2}, {5, 3}, {{5, 2}, 1, 2}},
    {13, {10, 2}, {10, 3}, {{10, 2}, 1, 2}},
    {14, {5, 5}, {5, 6}, {{5, 5}, 1, 2}},
    {15, {10, 5}, {10, 6}, {{10, 5}, 1, 2}},
    {GATE, BEFORE_GATE, AFTER_GATE, {{13, 6}, 2, 1}},
}};

/// Fixture-owned authored program and mutable draft. Borrow only while this object is stationary.
struct Courtyard final
{
    foundation::StaticArray<terrain::TerrainTile, 2> Tiles;
    foundation::StaticArray<RoomEnvelope, ROOM_COUNT> Rooms = ROOMS;
    foundation::StaticArray<PlanDoor, DOOR_COUNT> Doors = DOORS;
    foundation::StaticArray<RoomEnvelope, ROOM_COUNT + 1> ShortcutRooms{};
    foundation::StaticArray<PlanDoor, DOOR_COUNT + 1> ShortcutDoors{};
    BuildingInput Input;

    /// Keep only directed pairs seen in the complete or disconnected example.
    void ApplyExample(bool hasSouthLinks) noexcept;
    void MoveLoopPorts() noexcept;
    void AddShortcut() noexcept;

    [[nodiscard]] bool Prepare(bool shouldReverse = false, bool hasBadSeam = false) noexcept;
};
} // namespace ludus::world_demo::building
