#pragma once

// Canonical orders of EG1 sets. Each order compares the identifying key first and then every remaining field, so
// sorting gives the same result for any input order, even when an invalid set repeats a key.

#include <ludus/content/procedural/biome/biome_definition.h>

namespace ludus::content::procedural
{
[[nodiscard]] inline bool IsNumberBefore(float64 left, float64 right) noexcept
{
    return left < right;
}

[[nodiscard]] inline bool IsCurveBefore(const BiomeSuitabilityCurve& left, const BiomeSuitabilityCurve& right) noexcept
{
    if (left.Channel != right.Channel)
    {
        return left.Channel < right.Channel;
    }
    if (left.Units != right.Units)
    {
        return left.Units < right.Units;
    }
    if (left.Points.GetSize() != right.Points.GetSize())
    {
        return left.Points.GetSize() < right.Points.GetSize();
    }
    for (usize i = 0; i < left.Points.GetSize(); ++i)
    {
        if (left.Points[i].Value != right.Points[i].Value)
        {
            return IsNumberBefore(left.Points[i].Value, right.Points[i].Value);
        }
        if (left.Points[i].Suitability != right.Points[i].Suitability)
        {
            return IsNumberBefore(left.Points[i].Suitability, right.Points[i].Suitability);
        }
    }
    return false;
}

[[nodiscard]] inline bool IsTransitionBefore(const BiomeTransition& left, const BiomeTransition& right) noexcept
{
    if (left.Neighbour.GetView() != right.Neighbour.GetView())
    {
        return left.Neighbour.GetView() < right.Neighbour.GetView();
    }
    return IsNumberBefore(left.WidthMetres, right.WidthMetres);
}

[[nodiscard]] inline bool IsSlotBefore(const BiomePaletteSlot& left, const BiomePaletteSlot& right) noexcept
{
    if (left.Id.GetView() != right.Id.GetView())
    {
        return left.Id.GetView() < right.Id.GetView();
    }
    if (left.Kind != right.Kind)
    {
        return left.Kind < right.Kind;
    }
    return IsNumberBefore(left.DensityLimitPerSquareMetre, right.DensityLimitPerSquareMetre);
}

[[nodiscard]] inline bool IsSeasonBefore(const BiomeSeasonalVariant& left, const BiomeSeasonalVariant& right) noexcept
{
    if (left.Season != right.Season)
    {
        return left.Season < right.Season;
    }
    return left.Slot.GetView() < right.Slot.GetView();
}

[[nodiscard]] inline bool IsAssetBefore(const BiomePaletteAsset& left, const BiomePaletteAsset& right) noexcept
{
    if (left.Resource.View() != right.Resource.View())
    {
        return left.Resource.View() < right.Resource.View();
    }
    return left.Weight < right.Weight;
}

[[nodiscard]] inline bool IsBindingBefore(const BiomePaletteBinding& left, const BiomePaletteBinding& right) noexcept
{
    if (left.Biome.GetView() != right.Biome.GetView())
    {
        return left.Biome.GetView() < right.Biome.GetView();
    }
    if (left.Slot.GetView() != right.Slot.GetView())
    {
        return left.Slot.GetView() < right.Slot.GetView();
    }
    if (left.Assets.GetSize() != right.Assets.GetSize())
    {
        return left.Assets.GetSize() < right.Assets.GetSize();
    }
    for (usize i = 0; i < left.Assets.GetSize(); ++i)
    {
        if (IsAssetBefore(left.Assets[i], right.Assets[i]) == true)
        {
            return true;
        }
        if (IsAssetBefore(right.Assets[i], left.Assets[i]) == true)
        {
            return false;
        }
    }
    return false;
}
} // namespace ludus::content::procedural
