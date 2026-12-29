#include "region/region_world.h"

#include <ludus/gameplay/world/entity_id.h>
#include <ludus/gameplay/world/status.h>

namespace ludus::world_demo::region
{
namespace
{
constexpr uint32 MANIFEST_VERSION = 1;
constexpr usize DIRECTIONS = 4;
constexpr foundation::StaticArray<uint8, DIRECTIONS> LINKS{
    {REGION_LINK_EAST, REGION_LINK_SOUTH, REGION_LINK_WEST, REGION_LINK_NORTH}};
constexpr foundation::StaticArray<int32, DIRECTIONS> STEP_X{{1, 0, -1, 0}};
constexpr foundation::StaticArray<int32, DIRECTIONS> STEP_Z{{0, 1, 0, -1}};
} // namespace

Manifest MakeManifest(const RegionPlan& plan) noexcept
{
    Manifest manifest;
    if (plan.Tiles.IsEmpty() == true)
    {
        return manifest;
    }
    manifest.Region = plan.Tiles[0].Region;
    manifest.TileCount = static_cast<uint16>(plan.Products.GetSize());
    for (usize i = 0; i < plan.Products.GetSize(); ++i)
    {
        manifest.Tiles[i] = ComputeGenerationDigest(plan.Products[i]);
    }
    return manifest;
}

void WriteManifest(const Manifest& manifest, GenerationByteWriter& outWriter) noexcept
{
    outWriter.WriteUInt32(MANIFEST_VERSION);
    outWriter.WriteUInt32(manifest.Region);
    outWriter.WriteUInt16(manifest.TileCount);
    for (usize i = 0; i < manifest.TileCount; ++i)
    {
        outWriter.WriteDigest(manifest.Tiles[i]);
    }
    outWriter.WriteDigest(outWriter.ComputeDigest());
}

bool TryReadManifest(foundation::BorrowedView<const uint8> bytes, Manifest& outManifest) noexcept
{
    GenerationByteReader reader(bytes);
    Manifest manifest;
    const uint32 version = reader.ReadUInt32();
    manifest.Region = reader.ReadUInt32();
    manifest.TileCount = reader.ReadUInt16();
    if (reader.HasFailed() == true || version != MANIFEST_VERSION || manifest.Region == 0 || manifest.TileCount == 0 ||
        manifest.TileCount > MAX_REGION_TILES ||
        reader.GetRemainingSize() != (manifest.TileCount + usize{1}) * GENERATION_DIGEST_BYTES)
    {
        return false;
    }
    for (usize i = 0; i < manifest.TileCount; ++i)
    {
        manifest.Tiles[i] = reader.ReadDigest();
    }
    const usize size = bytes.GetSize() - GENERATION_DIGEST_BYTES;
    if (reader.ReadDigest() != ComputeGenerationDigest({bytes.GetDataOrNull(), size}) || reader.IsAtEnd() == false)
    {
        return false;
    }
    outManifest = manifest;
    return true;
}

bool RegionWorld::TryOpen(const Manifest& manifest, PlanPoint player) noexcept
{
    RegionWorld next;
    if (manifest.TileCount == 0 || manifest.TileCount > MAX_REGION_TILES ||
        next.mRegistry.TryInitialize(MAX_PLACEMENTS) != world::Status::Success ||
        next.mPlacements.TryInitialize(next.mRegistry) != world::Status::Success)
    {
        return false;
    }
    next.mManifest = manifest;
    next.mPlayer = player;
    *this = foundation::Move(next);
    return true;
}

bool RegionWorld::tryAdd(const Placement& placement) noexcept
{
    world::EntityId entity;
    if (mRegistry.TryCreate(entity) != world::Status::Success)
    {
        return false;
    }
    if (mPlacements.TryInsert(mRegistry, entity, placement) != world::Status::Success)
    {
        (void)mRegistry.TryRelease(entity);
        return false;
    }
    return true;
}

bool RegionWorld::TryLoadTile(foundation::BorrowedView<const uint8> bytes) noexcept
{
    RegionTile tile;
    if (bytes.GetSize() > MAX_TILE_BYTES || TryDecodeRegionTile(bytes, tile) == false ||
        tile.Region != mManifest.Region || tile.Tile >= mManifest.TileCount || mIsLoaded[tile.Tile] == true ||
        ComputeGenerationDigest(bytes) != mManifest.Tiles[tile.Tile] ||
        tile.Roads.GetSize() + tile.Lots.GetSize() > mRegistry.GetAvailable())
    {
        return false;
    }
    bool isAdded = true;
    for (const RegionRoad& road : tile.Roads)
    {
        isAdded = isAdded == true && tryAdd(
        {
            .Identity = road.Identity,
            .Tile = tile.Tile,
            .At = road.At,
            .Links = road.Links,
            .IsStreet = road.IsStreet,
        }) == true;
    }
    for (const RegionLot& lot : tile.Lots)
    {
        const bool isBuildable = lot.Use == RegionLotUse::Buildable;
        isAdded = isAdded == true && tryAdd(
        {
            .Identity = lot.Identity,
            .Kind = isBuildable == true ? PlacementKind::Lot : PlacementKind::Interior,
            .Tile = tile.Tile,
            .At = {static_cast<uint16>(lot.Identity.Slot % MAX_BUILDING_AXIS),
                   static_cast<uint16>(lot.Identity.Slot / MAX_BUILDING_AXIS)},
            .IsStreet = lot.Street != 0,
            .Frontage = lot.Frontage,
            .Assignment = lot.Assignment,
            .Style = lot.Style,
        }) == true;
    }
    if (isAdded == false)
    {
        UnloadTile(tile.Tile);
        return false;
    }
    mIsLoaded[tile.Tile] = true;
    return true;
}

void RegionWorld::UnloadTile(uint16 tile) noexcept
{
    // Removal may move the last value into the gap, so the same index is read again.
    usize index = 0;
    while (index < mPlacements.GetValues().GetSize())
    {
        if (mPlacements.GetValues()[index].Tile != tile)
        {
            ++index;
            continue;
        }
        const world::EntityId entity = mPlacements.GetOwners()[index];
        if (mPlacements.TryRemove(mRegistry, entity) != world::Status::Success ||
            mRegistry.TryRelease(entity) != world::Status::Success)
        {
            LUDUS_ASSERT(false);
            return;
        }
    }
    if (tile < mIsLoaded.GetSize())
    {
        mIsLoaded[tile] = false;
    }
}

bool RegionWorld::IsLoaded(uint16 tile) const noexcept
{
    return tile < mIsLoaded.GetSize() && mIsLoaded[tile] == true;
}

const Placement* RegionWorld::FindRoad(PlanPoint point) const noexcept
{
    for (const Placement& placement : mPlacements.GetValues())
    {
        if (placement.Kind == PlacementKind::Road && placement.At == point)
        {
            return &placement;
        }
    }
    return nullptr;
}

const Placement* RegionWorld::FindLot(uint16 slot) const noexcept
{
    for (const Placement& placement : mPlacements.GetValues())
    {
        if (placement.Kind != PlacementKind::Road && placement.Identity.Slot == slot)
        {
            return &placement;
        }
    }
    return nullptr;
}

bool RegionWorld::TryMove(PlanPoint destination) noexcept
{
    const Placement* const fromOrNull = FindRoad(mPlayer);
    if (fromOrNull == nullptr || FindRoad(destination) == nullptr)
    {
        return false;
    }
    for (usize i = 0; i < DIRECTIONS; ++i)
    {
        if ((fromOrNull->Links & LINKS[i]) != 0 && mPlayer.X + STEP_X[i] == destination.X &&
            mPlayer.Z + STEP_Z[i] == destination.Z)
        {
            mPlayer = destination;
            return true;
        }
    }
    return false;
}
} // namespace ludus::world_demo::region
