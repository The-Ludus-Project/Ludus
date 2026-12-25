#pragma once

// Private vocabulary of the habitat survey and plan: score layers, forward edges and access to the packed results.

#include "biome_text.h"

#include <ludus/content/procedural/biome/habitat_plan.h>
#include <ludus/foundation/containers/static_array.hpp>

#include <string_view>

namespace ludus::content::procedural
{
/// Optional sources of a survey, as bits of HabitatSurvey::mBoundSources.
inline constexpr uint8 HABITAT_CLASSIFICATION_BIT = 1U;
inline constexpr uint8 HABITAT_WATER_BIT = 1U << 1U;
inline constexpr uint8 HABITAT_COVER_BIT = 1U << 2U;

/// Step between neighbouring nodes.
struct HabitatStep final
{
    int32 X = 0;
    int32 Z = 0;
};
/// Edges a node owns; the other four belong to its neighbours. East and South come first, then the diagonals.
inline constexpr usize HABITAT_FORWARD_EDGE_COUNT = 4;
inline constexpr foundation::StaticArray<HabitatStep, HABITAT_FORWARD_EDGE_COUNT> HABITAT_FORWARD_STEPS = {
    HabitatStep{ .X = 1, .Z = 0 },
    HabitatStep{ .X = 0, .Z = 1 },
    HabitatStep{ .X = 1, .Z = 1 },
    HabitatStep{ .X = -1, .Z = 1 },
};

/// One scored layer: a species' general habitat, or one of its site rules.
struct HabitatLayer final
{
    usize Species = 0;
    const HabitatSpecies* ProfileOrNull = nullptr; ///< Nonnull once collected; borrowed from the recipe.
    const HabitatSiteRule* RuleOrNull = nullptr;   ///< Null for the general habitat.
    uint32 MinimumUnits = 0;
    foundation::Array<HabitatFactor> Factors;
};

[[nodiscard]] uint32 QuantizeHabitatSuitability(float64 suitability) noexcept;

/// Layers of a recipe in plan order: each species, then its site rules. False when storage is unavailable.
[[nodiscard]] bool TryCollectHabitatLayers(const HabitatRecipe& recipe,
                                           uint8 boundSources,
                                           foundation::Array<HabitatLayer>& outLayers) noexcept;

/// Fills a failure and returns its status.
[[nodiscard]] HabitatStatus FailHabitat(HabitatStatus status,
                                        std::string_view message,
                                        std::string_view nextStep,
                                        HabitatFailure& outFailure) noexcept;
[[nodiscard]] HabitatStatus FailHabitatAllocation(HabitatFailure& outFailure) noexcept;

/// Reaches the private results of the planner, surveys and plan.
struct HabitatPlanAccess final
{
    /// Derives a plan; defined with its stages in habitat_plan.cpp.
    class Builder;

    [[nodiscard]] static BiomeStatus
    Compile(const HabitatRecipe& recipe, HabitatPlanner& outPlanner, BiomeDiagnostics& outDiagnostics) noexcept;
};
} // namespace ludus::content::procedural
