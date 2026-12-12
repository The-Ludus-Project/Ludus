#pragma once

#include <ludus/content/terrain/terrain_fields.h>
#include <ludus/foundation/base/types.h>

#include <QJsonObject>
#include <QList>
#include <QString>

namespace ludus::editor
{
inline constexpr QLatin1StringView SAMPLED_TERRAIN_FIELD("sampledHeights");
inline constexpr QLatin1StringView SAMPLED_TERRAIN_SHAPE("Sampled Heights");
inline constexpr foundation::int32 SAMPLED_TERRAIN_RECIPE_VERSION = 4;
inline constexpr foundation::int32 MAX_TERRAIN_SAMPLES_PER_AXIS = 64;

struct SampledTerrainHeights final
{
    content::terrain::TerrainFieldGrid Grid{};
    QList<foundation::float32> ElevationsMetres;
    foundation::uint32 CellsPerPage = 0;
    foundation::float32 QuantumMetres = 0;
};

/// Read a rectangular, row-major field in local metres and its cooked page settings. Failure preserves outHeights.
[[nodiscard]] bool
ReadSampledTerrainHeights(const QJsonObject& source, SampledTerrainHeights& outHeights, QString& outError);

/// Put a validated sampled source and its derived footprint into the World recipe.
void SetSampledTerrainSource(const QJsonObject& source, QJsonObject& inoutRecipe);

/// Import sampled heights from a bounded JSON file. The World embeds the object after validation.
[[nodiscard]] bool ImportSampledTerrainHeights(const QString& path, QJsonObject& outSource, QString& outError);
} // namespace ludus::editor
