#pragma once

#include "internal/world_terrain_materials.h"

#include <QJsonValue>

namespace ludus::editor
{
/// Read the highland preset's protected rectangles from materialRules.highland.
[[nodiscard]] bool ReadHighlandClearings(const QJsonValue& value, TerrainRuleSet& inoutRules, QString& outError);

/// Apply EG3 before paint, leaving physical surface IDs from the terrain rules intact.
[[nodiscard]] bool DressHighlandGround(const QList<foundation::math::Vector3>& positionsMesh,
                                       const content::terrain::TerrainMaterialFields& fields,
                                       TerrainMaterialLayers& inoutLayers,
                                       QString& outError);
} // namespace ludus::editor
