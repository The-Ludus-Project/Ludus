#pragma once

// Which species and positions a habitat constraint applies to, shared by validation and the planner.

#include <ludus/content/procedural/biome/habitat_recipe.h>

namespace ludus::content::procedural
{
/// Whether a constraint applies to a species; an empty list applies to every species.
[[nodiscard]] inline bool IsHabitatSpeciesListed(const foundation::Array<BiomeIdentifier>& species,
                                                 std::string_view id) noexcept
{
    for (const BiomeIdentifier& listed : species)
    {
        if (listed.GetView() == id)
        {
            return true;
        }
    }
    return species.IsEmpty();
}

/// Whether a World position lies inside a no-spawn region; the bounds are inclusive.
[[nodiscard]] inline bool IsInsideNoSpawn(const HabitatNoSpawnRegion& region, float64 xMetres, float64 zMetres) noexcept
{
    return xMetres >= region.MinimumXMetres && xMetres <= region.MaximumXMetres && zMetres >= region.MinimumZMetres &&
           zMetres <= region.MaximumZMetres;
}
} // namespace ludus::content::procedural
