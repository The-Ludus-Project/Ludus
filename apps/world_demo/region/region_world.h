#pragma once

#include <ludus/content/procedural/architecture/region_plan.h>
#include <ludus/content/procedural/core/generation_bytes.h>
#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/gameplay/world/component_pool.hpp>
#include <ludus/gameplay/world/entity_registry.h>

namespace ludus::world_demo::region
{
using namespace content::procedural;
namespace world = gameplay::world;

inline constexpr usize MAX_PLACEMENTS = MAX_BUILDING_CELLS + MAX_REGION_LOTS;
inline constexpr usize MAX_TILE_BYTES = usize{64} * 1024;
inline constexpr GenerationCacheLimits CACHE_LIMITS{256, usize{1024} * 1024};

/// The accepted products of one region revision. Every tile a World loads must match it.
struct Manifest final
{
    uint32 Region = 0;
    uint16 TileCount = 0;
    foundation::StaticArray<GenerationDigest, MAX_REGION_TILES> Tiles{};
};

/// Describe an accepted plan. The digest covers each complete product.
[[nodiscard]] Manifest MakeManifest(const RegionPlan& plan) noexcept;
void WriteManifest(const Manifest& manifest, GenerationByteWriter& outWriter) noexcept;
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
    AssemblyIdentity Identity;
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
