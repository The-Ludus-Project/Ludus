#pragma once

// Canonical order of habitat recipe sets, shared by the source writer and the planner, so authoring order never
// reaches a plan or its digest.

#include <ludus/content/procedural/biome/habitat_recipe.h>
#include <ludus/foundation/containers/sort.hpp>

namespace ludus::content::procedural
{
/// Orders a set of entries by their Id member.
template <typename EntryType>
void SortHabitatEntries(foundation::Array<EntryType>& inoutEntries) noexcept
{
    foundation::Sort(inoutEntries.GetData(), inoutEntries.GetSize(), [](const EntryType& left, const EntryType& right) {
        return left.Id.GetView() < right.Id.GetView();
    });
}

inline void SortHabitatIdentifiers(foundation::Array<BiomeIdentifier>& inoutIdentifiers) noexcept
{
    foundation::Sort(
        inoutIdentifiers.GetData(),
        inoutIdentifiers.GetSize(),
        [](const BiomeIdentifier& left, const BiomeIdentifier& right) { return left.GetView() < right.GetView(); });
}

inline void SortHabitatSuitability(HabitatSuitability& inoutSuitability) noexcept
{
    foundation::Sort(inoutSuitability.Curves.GetData(),
                     inoutSuitability.Curves.GetSize(),
                     [](const HabitatCurve& left, const HabitatCurve& right) {
                         return left.Source != right.Source ? left.Source < right.Source
                                                            : left.Curve.Channel < right.Curve.Channel;
                     });
    foundation::Sort(inoutSuitability.Biomes.GetData(),
                     inoutSuitability.Biomes.GetSize(),
                     [](const HabitatBiomePreference& left, const HabitatBiomePreference& right) {
                         return left.Biome.GetView() < right.Biome.GetView();
                     });
}

/// Orders every set of a recipe; barrier points and curve points keep their meaningful order.
inline void SortHabitatRecipe(HabitatRecipe& inoutRecipe) noexcept
{
    for (HabitatSpecies& species : inoutRecipe.Species)
    {
        SortHabitatSuitability(species.Suitability);
        for (HabitatSiteRule& site : species.Sites)
        {
            SortHabitatSuitability(site.Suitability);
        }
        SortHabitatEntries(species.Sites);
        SortHabitatEntries(species.Corridors);
    }
    for (HabitatNoSpawnRegion& region : inoutRecipe.NoSpawn)
    {
        SortHabitatIdentifiers(region.Species);
    }
    for (HabitatBarrier& barrier : inoutRecipe.Barriers)
    {
        SortHabitatIdentifiers(barrier.Species);
    }
    SortHabitatEntries(inoutRecipe.Species);
    SortHabitatEntries(inoutRecipe.AuthoredSites);
    SortHabitatEntries(inoutRecipe.NoSpawn);
    SortHabitatEntries(inoutRecipe.Barriers);
    foundation::Sort(inoutRecipe.RemovedSites.GetData(),
                     inoutRecipe.RemovedSites.GetSize(),
                     [](uint64 left, uint64 right) { return left < right; });
}
} // namespace ludus::content::procedural
