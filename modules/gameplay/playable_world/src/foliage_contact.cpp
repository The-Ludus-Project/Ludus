#include "internal/foliage_contact.h"

#include <ludus/content/foliage_format/lufol.h>
#include <ludus/content/terrain/terrain_surface.h>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>

namespace ludus::gameplay::foliage::internal
{
using namespace foundation;
namespace surface = content::terrain;
namespace pages = content::foliage_pages;
namespace format = content::foliage_format;

bool HasContact(const surface::TerrainTile& tile, const pages::FoliagePageSetView& plants) noexcept
{
    const surface::TerrainTileDescription description = tile.GetDescription();
    const pages::FoliagePageSetHeader header = plants.GetHeader();
    pages::FoliagePage page;
    if (plants.TryGetPage(0, page) != pages::FoliagePageStatus::Ok || page.PageX != description.Address.X ||
        page.PageZ != description.Address.Z || header.OriginX != 0 || header.OriginZ != 0 ||
        header.PageSize != uint64{description.CellsPerSide} * format::LATTICE_UNITS_PER_TERRAIN_SAMPLE)
    {
        return false;
    }
    constexpr float64 LATTICE = format::LATTICE_UNITS_PER_TERRAIN_SAMPLE;
    constexpr float64 HEIGHT_UNIT_METRES = 1.0 / format::ROOT_HEIGHT_UNITS_PER_METRE;
    pages::FoliageLayer layer;
    uint32 nextLayer = 0;
    for (uint32 index = 0; index < page.PlacementCount; ++index)
    {
        pages::FoliagePlacement placement;
        if (plants.TryGetPlacement(index, placement) != pages::FoliagePageStatus::Ok)
        {
            return false;
        }
        while (nextLayer == 0 || layer.Id != placement.Layer)
        {
            if (plants.TryGetLayer(nextLayer++, layer) != pages::FoliagePageStatus::Ok)
            {
                return false;
            }
        }
        const pages::FoliageRoot root = pages::ComputeFoliageRoot(layer.CellSize, placement);
        const float64 x = static_cast<float64>(root.X - int64{page.PageX} * header.PageSize) / LATTICE;
        const float64 z = static_cast<float64>(root.Z - int64{page.PageZ} * header.PageSize) / LATTICE;
        surface::TerrainSurfaceSample sample;
        if (surface::TrySampleTerrainTile(tile, x, z, sample) != surface::TerrainTileStatus::Success ||
            math::Abs(sample.HeightMetres - placement.Height * HEIGHT_UNIT_METRES) > HEIGHT_UNIT_METRES)
        {
            return false;
        }
    }
    return true;
}
} // namespace ludus::gameplay::foliage::internal
