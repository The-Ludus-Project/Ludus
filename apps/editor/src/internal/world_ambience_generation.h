#pragma once

#include <ludus/content/ambience/ambience_zones.h>
#include <ludus/foundation/base/types.h>

#include <QString>
#include <QStringList>

// Generates a World's ambience zones from its terrain, the project's biomes and the terrain's water.
namespace ludus::editor
{
class WorldDocument;

/// What an author chooses for one generation.
struct WorldAmbienceRequest final
{
    QString Terrain;                ///< Terrain entity key.
    QString Recipe;                 ///< Project-relative biome recipe; empty without biomes.
    bool ShouldIncludeWater = true; ///< Whether the terrain's rivers and lakes make a zone.
    foundation::float64 WaterReachMetres = content::ambience::DEFAULT_AMBIENCE_WATER_REACH_METRES;
    bool ShouldRestoreRemoved = false; ///< Whether generated zones that the author removed return.
};

/// Project-relative paths of the biome recipes in a project, sorted.
[[nodiscard]] QStringList ListWorldBiomeRecipes(const QString& projectRoot);

/// Generate the zones again. Fields that the author changed and zones that the author added stay as they are.
/// @param previous Zones before this generation.
/// @param outZones Replaced only on success; may not alias previous.
/// @param outSummary One line per zone: what happened to it and the area it covers.
/// @param outError On failure, names the terrain, file or field and the repair.
[[nodiscard]] bool TryGenerateWorldAmbienceZones(const WorldDocument& world,
                                                 const QString& projectRoot,
                                                 const WorldAmbienceRequest& request,
                                                 const content::ambience::AmbienceZones& previous,
                                                 content::ambience::AmbienceZones& outZones,
                                                 QStringList& outSummary,
                                                 QString& outError);
} // namespace ludus::editor
