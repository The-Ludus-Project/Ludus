#pragma once

// Orders and lookups of EG2 classification recipes shared by the source writer and the classifier.

#include <ludus/content/procedural/biome/biome_classification.h>

namespace ludus::content::procedural
{
[[nodiscard]] inline bool IsIdentifierBefore(const BiomeIdentifier& left, const BiomeIdentifier& right) noexcept
{
    return left.GetView() < right.GetView();
}

/// Whether the recipe enables a biome; an empty list enables every definition.
[[nodiscard]] inline bool IsBiomeEnabled(const BiomeClassificationRecipe& recipe, std::string_view id) noexcept
{
    for (const BiomeIdentifier& enabled : recipe.Biomes)
    {
        if (enabled.GetView() == id)
        {
            return true;
        }
    }
    return recipe.Biomes.IsEmpty();
}
} // namespace ludus::content::procedural
