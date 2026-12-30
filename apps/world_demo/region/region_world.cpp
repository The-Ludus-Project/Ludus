#include "region/region_world.h"

#include <ludus/gameplay/world/entity_id.h>
#include <ludus/gameplay/world/status.h>

namespace ludus::world_demo::region
{
namespace
{
using foundation::int32;
using foundation::StaticArray;

constexpr uint32 MANIFEST_VERSION = 1;
constexpr usize DIGEST_BYTES = sizeof(content::Digest::Data);

/// Followed by one digest per tile and the digest of everything before it.
struct ManifestHeader final
{
    uint32 Version = 0;
    uint32 Region = 0;
    uint16 TileCount = 0;

    template <typename SelfType, typename VisitorType>
    static constexpr void VisitFields(SelfType& inoutSelf, const VisitorType& visit) noexcept
    {
        visit(inoutSelf.Version);
        visit(inoutSelf.Region);
        visit(inoutSelf.TileCount);
    }
};
constexpr usize HEADER_BYTES = GetRecordBytes<ManifestHeader>();

[[nodiscard]] content::Digest Hash(foundation::BorrowedView<const uint8> bytes) noexcept
{
    return content::Hash({bytes.GetDataOrNull(), bytes.GetSize()});
}

constexpr usize DIRECTIONS = 4;
constexpr StaticArray<uint8, DIRECTIONS> LINKS{
    {REGION_LINK_EAST, REGION_LINK_SOUTH, REGION_LINK_WEST, REGION_LINK_NORTH}};
constexpr StaticArray<int32, DIRECTIONS> STEP_X{{1, 0, -1, 0}};
constexpr StaticArray<int32, DIRECTIONS> STEP_Z{{0, 1, 0, -1}};
} // namespace

Manifest MakeManifest(uint32 region, foundation::BorrowedView<const foundation::Array<uint8>> products) noexcept
{
    Manifest manifest;
    if (products.IsEmpty() == true || products.GetSize() > MAX_REGION_TILES)
    {
        return manifest;
    }
    manifest.Region = region;
    manifest.TileCount = static_cast<uint16>(products.GetSize());
    for (usize i = 0; i < products.GetSize(); ++i)
    {
        manifest.Tiles[i] = Hash({products[i].GetData(), products[i].GetSize()});
    }
    return manifest;
}

bool TryWriteManifest(const Manifest& manifest, foundation::Array<uint8>& outBytes) noexcept
{
    StaticArray<uint8, HEADER_BYTES> header{};
    const ManifestHeader record{MANIFEST_VERSION, manifest.Region, manifest.TileCount};
    bool isOk = TryEncodeRecord(record, header) == true && outBytes.TryAddRange(header) == true;
    for (usize i = 0; i < manifest.TileCount; ++i)
    {
        isOk = isOk == true && outBytes.TryAddRange({manifest.Tiles[i].Data, DIGEST_BYTES}) == true;
    }
    const content::Digest digest = Hash({outBytes.GetData(), outBytes.GetSize()});
    return isOk == true && outBytes.TryAddRange({digest.Data, DIGEST_BYTES}) == true;
}

bool TryReadManifest(foundation::BorrowedView<const uint8> bytes, Manifest& outManifest) noexcept
{
    ManifestHeader header;
    if (TryDecodeRecord(bytes, header) == false || header.Version != MANIFEST_VERSION || header.Region == 0 ||
        header.TileCount == 0 || header.TileCount > MAX_REGION_TILES ||
        bytes.GetSize() != HEADER_BYTES + (header.TileCount + usize{1}) * DIGEST_BYTES)
    {
        return false;
    }
    const auto readDigest = [&](usize index) noexcept {
        content::Digest digest;
        for (usize i = 0; i < DIGEST_BYTES; ++i)
        {
            digest.Data[i] = bytes[HEADER_BYTES + index * DIGEST_BYTES + i];
        }
        return digest;
    };
    if (readDigest(header.TileCount) != Hash({bytes.GetDataOrNull(), bytes.GetSize() - DIGEST_BYTES}))
    {
        return false;
    }
    Manifest manifest{header.Region, header.TileCount};
    for (usize i = 0; i < header.TileCount; ++i)
    {
        manifest.Tiles[i] = readDigest(i);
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
    if (TryDecodeRegionTile(bytes, tile) == false || tile.Region != mManifest.Region ||
        tile.Tile >= mManifest.TileCount || mIsLoaded[tile.Tile] == true || Hash(bytes) != mManifest.Tiles[tile.Tile] ||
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
            .At = GetPlanPoint(lot.Identity.Slot),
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
