#pragma once

// The game side of the regional trial. It reads published tiles and never links the planner.

#include <ludus/content/content.h>
#include <ludus/content/plan_format/plan_cell.h>
#include <ludus/content/plan_format/region_tile_format.h>
#include <ludus/content/region_tiles/region_tile.h>
#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/gameplay/world/component_pool.hpp>
#include <ludus/gameplay/world/entity_registry.h>

namespace ludus::world_demo::region
{
using namespace content::plan_format;
using namespace content::region_tiles;
namespace world = gameplay::world;

inline constexpr usize MAX_PLACEMENTS = MAX_PLAN_CELLS + MAX_REGION_LOTS;

/// The accepted products of one region revision. Every tile a World loads must match it.
struct Manifest final
{
    uint32 Region = 0;
    uint16 TileCount = 0;
    foundation::StaticArray<content::Digest, MAX_REGION_TILES> Tiles{};
};

/// Name the complete products of one revision, in strip order.
[[nodiscard]] Manifest MakeManifest(uint32 region,
                                    foundation::BorrowedView<const foundation::Array<uint8>> products) noexcept;
/// Append the encoded manifest. False when an allocation fails.
[[nodiscard]] bool TryWriteManifest(const Manifest& manifest, foundation::Array<uint8>& outBytes) noexcept;
[[nodiscard]] bool TryReadManifest(foundation::BorrowedView<const uint8> bytes, Manifest& outManifest) noexcept;

enum class PlacementKind : uint8
{
    Road,
    Lot,
    Interior,
};

/// One entity of the streamed region.
struct Placement final
{
    RegionIdentity Identity;
    PlacementKind Kind = PlacementKind::Road;
    uint16 Tile = 0;
    PlanPoint At;
    /// REGION_LINK_* flags of a road.
    uint8 Links = 0;
    /// The authored street, for its road cells and the lots it serves.
    bool IsStreet = false;
    uint16 Frontage = 0;
    uint16 Assignment = 0;
    uint16 Style = 0;
    bool operator==(const Placement&) const noexcept = default;
};

/// A region whose tiles load and unload independently. The player walks the roads of loaded tiles.
class RegionWorld final
{
public:
    /// Start an empty World for one accepted revision, with the player at a road cell that may not be loaded yet.
    [[nodiscard]] bool TryOpen(const Manifest& manifest, PlanPoint player) noexcept;
    /// Add a tile. Refuses bytes that are not in the manifest and a tile that is loaded; the World is then unchanged.
    [[nodiscard]] bool TryLoadTile(foundation::BorrowedView<const uint8> bytes) noexcept;
    /// Remove a tile's entities.
    void UnloadTile(uint16 tile) noexcept;
    [[nodiscard]] bool IsLoaded(uint16 tile) const noexcept;
    /// Step to a linked neighbor whose tile is loaded.
    [[nodiscard]] bool TryMove(PlanPoint destination) noexcept;
    [[nodiscard]] const Placement* FindRoad(PlanPoint point) const noexcept;
    [[nodiscard]] const Placement* FindLot(uint16 slot) const noexcept;
    [[nodiscard]] LUDUS_INLINE PlanPoint GetPlayer() const noexcept
    {
        return mPlayer;
    }
    [[nodiscard]] LUDUS_INLINE foundation::BorrowedView<const Placement> GetPlacements() const noexcept
    {
        return mPlacements.GetValues();
    }

private:
    [[nodiscard]] bool tryAdd(const Placement& placement) noexcept;

    world::EntityRegistry mRegistry;
    world::ComponentPool<Placement> mPlacements;
    Manifest mManifest;
    foundation::StaticArray<bool, MAX_REGION_TILES> mIsLoaded{};
    PlanPoint mPlayer;
};
} // namespace ludus::world_demo::region
