#pragma once

#include <ludus/content/foliage_pages/foliage_pages.h>
#include <ludus/content/terrain/terrain_tile.h>

namespace ludus::gameplay::foliage::internal
{
[[nodiscard]] bool HasContact(const content::terrain::TerrainTile& tile,
                              const content::foliage_pages::FoliagePageSetView& plants) noexcept;
} // namespace ludus::gameplay::foliage::internal
