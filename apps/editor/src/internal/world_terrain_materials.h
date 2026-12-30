#pragma once

#include "internal/world_terrain_stroke.h"

#include <ludus/content/terrain/terrain_materials.h>
#include <ludus/foundation/base/types.h>
#include <ludus/foundation/math/vector.hpp>

#include <QJsonObject>
#include <QList>
#include <QRectF>
#include <QString>
#include <QStringList>

namespace ludus::editor
{
inline constexpr QLatin1StringView TERRAIN_RULES_FIELD("materialRules");

/// Parsed World payload. An absent payload selects the original unquantized surface.
struct TerrainRuleSet final
{
    QList<content::terrain::TerrainMaterialRule> Rules;
    QStringList Names;
    foundation::uint64 Seed = 0;
    bool HasHighland = false; ///< Project the highland biome weights before painting.
    QList<QRectF> Clearings;  ///< Protected terrain-local XZ bounds in metres.
};

/// Source samples and their visual pages. Only an explicit physicalId writes the independent soil field.
struct TerrainMaterialLayers final
{
    TerrainRuleSet Source;
    content::terrain::TerrainFieldGrid Grid{};
    content::terrain::TerrainPatchLayout Layout{};
    /// Normalized per-rule contributions before paint, then global ID layers after paint.
    QList<foundation::float32> Generated;
    QList<foundation::float32> Composed;
    QList<foundation::uint16> PhysicalIds;
    QList<foundation::uint16> WoodlandMask;
    QList<foundation::uint16> RockMask;
    QList<foundation::uint16> ScreeMask;
    QList<content::terrain::TerrainPatchPalette> Palettes;
    QList<content::terrain::TerrainMaterialWeights> Weights;
    QList<content::terrain::TerrainPatchUpdate> Updates;
};

/// Validate the optional authored rules. Report the offending rule and preserve the output on failure.
[[nodiscard]] bool ReadTerrainRules(const QJsonObject& recipe, TerrainRuleSet& outRules, QString& outError);

/// Apply the ordered stroke layer by global ID and refresh changed patch footprints transactionally.
/// The fields borrow the final mesh's heights, slope and wetness for the duration of this call.
[[nodiscard]] bool CookTerrainMaterials(const TerrainRuleSet& source,
                                        const content::terrain::TerrainFieldGrid& grid,
                                        foundation::uint32 cellsPerPage,
                                        const QList<TerrainStroke>& paint,
                                        const QList<foundation::math::Vector3>& positionsMesh,
                                        const content::terrain::TerrainMaterialFields& fields,
                                        TerrainMaterialLayers& inoutLayers,
                                        QString& outError);

/// Quantized palette and weights of the canonical patch owning a row-major grid sample.
struct TerrainMaterialSample final
{
    content::terrain::TerrainPatchPalette Palette;
    content::terrain::TerrainMaterialWeights Weights;
};

[[nodiscard]] TerrainMaterialSample GetTerrainMaterialSample(const TerrainMaterialLayers& layers,
                                                             foundation::usize sample);
[[nodiscard]] QString DescribeTerrainMaterialSample(const TerrainMaterialLayers& layers,
                                                    foundation::math::Vector2 positionMesh);
} // namespace ludus::editor
