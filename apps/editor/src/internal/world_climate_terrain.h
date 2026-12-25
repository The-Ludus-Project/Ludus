#pragma once

#include "internal/world_climate_generation.h"

#include <ludus/content/procedural/environment/environment_fields.h>
#include <ludus/foundation/math/vector.hpp>

#include <QJsonObject>
#include <QList>
#include <QString>

// The World terrain that shapes a generated climate, read as EG0 environment fields
// (docs/architecture/environment-generation.md#seasonal-climates-eg5-implemented).
namespace ludus::editor
{
class WorldDocument;

/// Terrain entities of the World, in document order.
[[nodiscard]] QList<WorldClimateTerrain> ListClimateTerrains(const WorldDocument& world);

/// A terrain entity that lies on the World axes.
struct WorldTerrainPlacement final
{
    QString Name;                              ///< Entity name.
    QJsonObject Recipe;                        ///< Terrain component.
    foundation::math::Vector3d OriginWorld{};  ///< Entity position.
    foundation::math::Vector3d Scale{1, 1, 1}; ///< Positive entity scale.
};
/// Read where a terrain lies. A rotated or mirrored terrain is refused.
/// @param alternative What an author can do instead, ending a repair sentence, such as "choose No terrain".
/// @param outPlacement Replaced only on success.
/// @param outError On failure, names the terrain and the repair.
[[nodiscard]] bool TryReadTerrainPlacement(const WorldDocument& world,
                                           const QString& key,
                                           const QString& alternative,
                                           WorldTerrainPlacement& outPlacement,
                                           QString& outError);

/// Build the EG0 height and exposure fields of a terrain entity in World metres.
/// @param key Terrain entity key; empty gives fields without terrain.
/// @param outFields Replaced only on success.
/// @param outError On failure, names the terrain and the repair.
[[nodiscard]] bool TryBuildClimateTerrainFields(const WorldDocument& world,
                                                const QString& key,
                                                content::procedural::EnvironmentFieldSet& outFields,
                                                QString& outError);
} // namespace ludus::editor
