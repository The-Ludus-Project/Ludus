#pragma once

#include "internal/world_climate_generation.h"

#include <ludus/content/procedural/environment/environment_fields.h>

#include <QList>
#include <QString>

// The World terrain that shapes a generated climate, read as EG0 environment fields
// (docs/architecture/environment-generation.md#seasonal-climates-eg5-implemented).
namespace ludus::editor
{
class WorldDocument;

/// Terrain entities of the World, in document order.
[[nodiscard]] QList<WorldClimateTerrain> ListClimateTerrains(const WorldDocument& world);

/// Build the EG0 height and exposure fields of a terrain entity in World metres.
/// @param key Terrain entity key; empty gives fields without terrain.
/// @param outFields Replaced only on success.
/// @param outError On failure, names the terrain and the repair.
[[nodiscard]] bool TryBuildClimateTerrainFields(const WorldDocument& world,
                                                const QString& key,
                                                content::procedural::EnvironmentFieldSet& outFields,
                                                QString& outError);
} // namespace ludus::editor
