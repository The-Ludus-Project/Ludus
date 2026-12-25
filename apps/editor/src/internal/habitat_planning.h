#pragma once

// Planning behind Tools > Wildlife Habitat: reads a habitat recipe from text, plans it over the environment fields of
// one World terrain with Ludus::ProceduralBiome, and expresses map actions as edits of the recipe
// (docs/architecture/environment-generation.md#wildlife-habitat-and-corridors-wb08-implemented).

#include <ludus/content/procedural/biome/biome_classification.h>
#include <ludus/content/procedural/biome/habitat_plan.h>
#include <ludus/content/procedural/biome/habitat_recipe.h>
#include <ludus/content/procedural/environment/environment_fields.h>
#include <ludus/foundation/base/types.h>

#include <QList>
#include <QString>

namespace ludus::editor
{
/// A biome recipe source and the definitions it may enable, as text.
struct HabitatBiomeInputs final
{
    QString Recipe;             ///< Text of a *.biomerecipe.json source.
    QList<QString> Definitions; ///< Texts of the project's *.biome.json sources.
};

/// One plan with everything it was made from, so the map can explain it after the recipe text changes.
struct HabitatPlanningResult final
{
    content::procedural::EnvironmentFieldSet Fields;         ///< Fields of the terrain.
    content::procedural::BiomeClassification Classification; ///< Biomes; empty when no biome recipe was chosen.
    content::procedural::HabitatWater Water;                 ///< Water; empty when the recipe authors none.
    bool HasClassification = false;                          ///< Whether Classification is an input.
    bool HasWater = false;                                   ///< Whether Water is an input.
    content::procedural::HabitatPlanner Planner;             ///< Validated recipe.
    content::procedural::HabitatPlan Plan;                   ///< Derived plan.

    /// The optional inputs; valid while this result stays in place.
    [[nodiscard]] content::procedural::HabitatSources GetSources() const noexcept;
};

/// Read a recipe source.
/// @param outError On failure, names the property and the next step.
[[nodiscard]] bool
TryReadHabitatText(const QString& text, content::procedural::HabitatRecipe& outRecipe, QString& outError);

/// Write a recipe in canonical form.
[[nodiscard]] bool
TryWriteHabitatText(const content::procedural::HabitatRecipe& recipe, QString& outText, QString& outError);

/// Validate a recipe and plan it over a terrain.
/// @param text Recipe source.
/// @param biomesOrNull Biome inputs, or null to plan without biomes.
/// @param inoutResult Holds the fields to plan over in Fields; every other member is replaced. Its contents are
/// unspecified on failure, so plan into a candidate.
/// @param outError On failure, names the cause and the next step.
[[nodiscard]] bool TryPlanHabitat(const QString& text,
                                  const HabitatBiomeInputs* biomesOrNull,
                                  HabitatPlanningResult& inoutResult,
                                  QString& outError);

/// A recipe to start from: one grazing species with shelter, pasture and a seasonal corridor between them.
[[nodiscard]] QString MakeStarterHabitatText();

/// Turn a proposed site into an authored one at the same position, so later derivations keep it.
/// @return Whether the site was added; false when it is already authored or the recipe is full.
[[nodiscard]] bool TryKeepHabitatSite(const HabitatPlanningResult& result,
                                      foundation::usize site,
                                      content::procedural::HabitatRecipe& inoutRecipe);
/// Remove a site: an authored site leaves the recipe, and a proposal is listed as removed.
[[nodiscard]] bool TryRemoveHabitatSite(const HabitatPlanningResult& result,
                                        foundation::usize site,
                                        content::procedural::HabitatRecipe& inoutRecipe);
/// Add a straight barrier for every species. False when the points coincide or the recipe is full.
[[nodiscard]] bool TryAddHabitatBarrier(const content::procedural::HabitatPoint& start,
                                        const content::procedural::HabitatPoint& end,
                                        content::procedural::HabitatRecipe& inoutRecipe);
/// Add a no-spawn rectangle for every species between two opposite corners. False when it is empty or the recipe is
/// full.
[[nodiscard]] bool TryAddHabitatNoSpawn(const content::procedural::HabitatPoint& start,
                                        const content::procedural::HabitatPoint& end,
                                        content::procedural::HabitatRecipe& inoutRecipe);
} // namespace ludus::editor
