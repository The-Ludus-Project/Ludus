#include <ludus/gameplay/playable_world/playable_voxel.h>

#include "internal/manifest_reader.h"

#include <ludus/content/content.h>
#include <ludus/content/voxel/voxel_cook.h>
#include <ludus/foundation/containers/sorted_map.hpp>

#include <span>

namespace ludus::first_person
{
using namespace foundation;
using parsing::JsonValue;
namespace format = content::scene_format;

namespace
{
/// Read the palette index of each of the grid's scene objects, in scene order.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the grid's palette list, then the scene's objects.
bool ReadObjects(JsonValue palette,
                 JsonValue objects,
                 const resources::SceneDefinition& scene,
                 PlayerVoxelGrid& inoutGrid) noexcept
{
    if (palette.Array() == false)
    {
        return false;
    }
    SortedMap<uint64, bool> materials;
    parsing::JsonArrayReader materialReader(palette);
    parsing::JsonArrayReader objectReader(objects);
    for (usize index = 0; index < scene.Objects.GetSize(); ++index)
    {
        const JsonValue object = objectReader.ReadNext();
        std::string_view entity;
        if (object.Get("entity").String(entity) == false)
        {
            return false;
        }
        if (entity != inoutGrid.Entity)
        {
            continue;
        }
        bool isCollider = true;
        uint64 material = 0;
        // The cells collide, so an object that also collided as a mesh would keep blocking after an edit.
        if (object.Get("staticCollider").Boolean(isCollider) == false || isCollider == true ||
            materialReader.ReadNext().Integer(material) == false || material == 0 ||
            material > inoutGrid.Grid.Palette.GetSize() || materials.TryAddInPlace(material, true).Inserted == false ||
            inoutGrid.Objects.TryAdd({ .ObjectIndex = index, .Material = static_cast<uint16>(material) }) == false)
        {
            return false;
        }
    }
    return materialReader.ReadNext().Valid() == false;
}
} // namespace

bool TryReadPlayableVoxels(JsonValue value,
                           JsonValue objects,
                           const resources::SceneDefinition& scene,
                           BorrowedView<const uint8> bytes,
                           Array<PlayerVoxelGrid>& outGrids) noexcept
{
    if (value.Array() == false || value.Count() == 0 || value.Count() > format::MAX_PLAYABLE_VOXEL_GRIDS ||
        objects.Count() != scene.Objects.GetSize() || bytes.IsValid() == false ||
        bytes.GetSize() > format::MAX_PLAYABLE_VOXEL_BYTES)
    {
        return false;
    }
    Array<PlayerVoxelGrid> grids;
    usize offset = 0;
    for (usize index = 0; index < value.Count(); ++index)
    {
        const JsonValue record = value.At(index);
        PlayerVoxelGrid grid;
        uint64 size = 0;
        std::string_view digest;
        if (record.Fields({"entity", "objectToWorld", "bytes", "sha256", "palette"}) == false ||
            record.Get("entity").String(grid.Entity) == false || grid.Entity.empty() == true ||
            detail::ReadAffineFrame(record.Get("objectToWorld"), grid.ObjectToWorld) == false ||
            record.Get("bytes").Integer(size) == false || size == 0 || size > bytes.GetSize() - offset ||
            record.Get("sha256").String(digest) == false)
        {
            return false;
        }
        for (const PlayerVoxelGrid& previous : grids)
        {
            if (previous.Entity == grid.Entity)
            {
                return false;
            }
        }
        const std::span<const uint8> asset(bytes.GetDataOrNull() + offset, static_cast<usize>(size));
        if (detail::MatchesDigest(digest, content::Hash(asset)) == false ||
            content::voxel::TryDecodeVoxelAsset({asset.data(), asset.size()}, grid.Grid).IsSuccess() == false ||
            ReadObjects(record.Get("palette"), objects, scene, grid) == false || grids.TryAdd(Move(grid)) == false)
        {
            return false;
        }
        offset += static_cast<usize>(size);
    }
    if (offset != bytes.GetSize())
    {
        return false;
    }
    outGrids = Move(grids);
    return true;
}
} // namespace ludus::first_person
