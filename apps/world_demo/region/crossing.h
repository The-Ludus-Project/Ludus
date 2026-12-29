#pragma once

#include "region/region_world.h"

#include <ludus/content/procedural/architecture/region_plan.h>
#include <ludus/content/procedural/core/generation_cache.h>
#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/static_array.hpp>

namespace ludus::world_demo::region
{
using namespace content::procedural;
namespace terrain = content::terrain;

inline constexpr GenerationCacheLimits CACHE_LIMITS{256, usize{1024} * 1024};
inline constexpr uint16 TILE_EDGE = 16;
inline constexpr uint16 TILE_COUNT = 2;
inline constexpr uint16 COLUMNS = TILE_EDGE * TILE_COUNT;
inline constexpr uint32 REGION = 1207;
inline constexpr uint16 NEAR_CROSSING = 1;
inline constexpr uint16 FAR_CROSSING = 2;
inline constexpr uint16 NEAR_ROW = 9;
inline constexpr uint16 FAR_ROW = 13;
inline constexpr uint16 WEST_JUNCTION = 3;
inline constexpr uint16 EAST_JUNCTION = 4;
inline constexpr uint16 STREET = 5;
inline constexpr uint16 STREET_ROW = 7;
inline constexpr uint16 BLOCK = 6;
inline constexpr uint16 LANDMARK_ANCHOR = 7;
inline constexpr uint16 LANDMARK = 8;
inline constexpr uint16 LANDMARK_STYLE = 9;
inline constexpr uint16 FRONTAGE = 4;
inline constexpr uint16 WIDE_FRONTAGE = 5;
inline constexpr uint16 LOT_DEPTH = 5;
inline constexpr PlanPoint START{1, 12};
inline constexpr PlanPoint GOAL{30, 12};
inline constexpr PlanPoint WEST_STOP{8, STREET_ROW};
inline constexpr PlanPoint EAST_STOP{24, STREET_ROW};
/// Slot of the lot at the eastern junction under FRONTAGE.
inline constexpr uint16 CORNER_LOT = 6 * MAX_BUILDING_AXIS + 22;
/// Slot of the lot that takes its place under WIDE_FRONTAGE.
inline constexpr uint16 WIDE_CORNER_LOT = 6 * MAX_BUILDING_AXIS + 21;

/// Describe a plan for the game.
[[nodiscard]] Manifest MakeManifest(const RegionPlan& plan) noexcept;

/// Fixture-owned authored region on two terrain tiles that meet at world column zero. Every edit starts from
/// Prepare. Borrow Input only while this object is stationary.
struct Crossing final
{
    static constexpr usize MAX_OBSTACLES = 8;
    static constexpr usize BLOCK_AREAS = 4;
    static constexpr usize MAX_MANUAL = 8;

    foundation::StaticArray<terrain::TerrainTile, TILE_COUNT> Tiles;
    foundation::StaticArray<PlanArea, MAX_OBSTACLES> Obstacles{};
    usize ObstacleCount = 0;
    foundation::StaticArray<RegionInterface, 2> Interfaces{};
    foundation::StaticArray<RegionManualLot, MAX_MANUAL> ManualLots{};
    RegionAnchor Anchor;
    RegionAssignment Assignment;
    RegionInput Input;

    /// Cook the ground and restore the authored inputs.
    [[nodiscard]] bool Prepare() noexcept;
    /// Close cells to the road.
    void Close(PlanArea area) noexcept;
    /// Force the road through the near crossing.
    void LockNearCrossing() noexcept;
    /// Close the road segment south of the western junction. A detour remains.
    void CloseWestSegment() noexcept;
    /// Cut the western junction off from the start.
    void SeverWestJunction() noexcept;
    /// Leave the eastern side only the far crossing.
    void CloseNearCrossingFromEast() noexcept;
    /// Leave the western side only the near crossing.
    void CloseFarCrossingFromWest() noexcept;
    /// Move the street's eastern end so the last two columns of the block lose their frontage.
    /// The landmark's anchor moves with the end.
    void ShortenStreet() noexcept;
    /// Author the partition by hand.
    /// @param isCorrected False draws the lot beside the notch as one rectangle, which leaves the block.
    void SplitByHand(bool isCorrected) noexcept;
    /// Bind the landmark to one exact lot instead of its anchor's surroundings.
    void BindLot(uint16 slot) noexcept;
};
} // namespace ludus::world_demo::region
