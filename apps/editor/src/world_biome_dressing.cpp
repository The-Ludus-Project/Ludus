#include "internal/world_biome_dressing.h"

#include "internal/world_terrain_stroke.h"

#include <ludus/content/procedural/biome/biome_dressing.h>
#include <ludus/content/procedural/environment/environment_fields.h>
#include <ludus/foundation/base/types.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>

#include <QJsonArray>
#include <QJsonObject>

namespace ludus::editor
{
namespace
{
using namespace foundation;
namespace procedural = content::procedural;
constexpr qsizetype MAX_CLEARINGS = 64;
constexpr qsizetype RECTANGLE_COMPONENTS = 4;
constexpr qsizetype LAST_Z = RECTANGLE_COMPONENTS - 1;

[[nodiscard]] QList<uint16> CopyMask(const Array<uint16>& values)
{
    return {values.GetData(), values.GetData() + values.GetSize()};
}
} // namespace

bool ReadHighlandClearings(const QJsonValue& value, TerrainRuleSet& inoutRules, QString& outError)
{
    const QJsonObject object = value.toObject();
    const QJsonValue clear = object.value(QStringLiteral("clear"));
    if (object.size() != 1 || clear.isArray() == false || clear.toArray().size() > MAX_CLEARINGS)
    {
        outError = QStringLiteral("Highland needs a clear array of up to %1 route or building rectangles. "
                                  "Use an empty array for open ground.")
                       .arg(MAX_CLEARINGS);
        return false;
    }
    const QJsonArray rectangles = clear.toArray();
    for (const QJsonValue item : rectangles)
    {
        const QJsonArray bounds = item.toArray();
        const auto isNumber = [](const QJsonValue& coordinate) {
            return coordinate.isDouble() == true && math::IsFinite(coordinate.toDouble()) == true;
        };
        if (bounds.size() != RECTANGLE_COMPONENTS || isNumber(bounds[0]) == false || isNumber(bounds[1]) == false ||
            isNumber(bounds[2]) == false || isNumber(bounds[LAST_Z]) == false ||
            bounds[0].toDouble() >= bounds[2].toDouble() || bounds[1].toDouble() >= bounds[LAST_Z].toDouble())
        {
            outError = QStringLiteral("Highland clearing %1 needs [minX, minZ, maxX, maxZ] in terrain metres "
                                      "with positive width and depth.")
                           .arg(inoutRules.Clearings.size() + 1);
            return false;
        }
        inoutRules.Clearings.append(QRectF(QPointF(bounds[0].toDouble(), bounds[1].toDouble()),
                                           QPointF(bounds[2].toDouble(), bounds[LAST_Z].toDouble())));
    }
    inoutRules.HasHighland = true;
    return true;
}

bool DressHighlandGround(const QList<math::Vector3>& positionsMesh,
                         const content::terrain::TerrainMaterialFields& fields,
                         TerrainMaterialLayers& inoutLayers,
                         QString& outError)
{
    constexpr StaticArray<uint16, procedural::BIOME_DRESSING_PLANES> MATERIALS{terrain_palette::GRASS,
                                                                               terrain_palette::DIRT,
                                                                               terrain_palette::ROCK};
    const TerrainRuleSet& source = inoutLayers.Source;
    if (static_cast<usize>(source.Rules.size()) != MATERIALS.GetSize())
    {
        outError = QStringLiteral("Highland needs one rule each for grass, dirt and rock. Keep those three rules or "
                                  "remove highland to use custom weights.");
        return false;
    }
    const usize count = static_cast<usize>(positionsMesh.size());
    procedural::EnvironmentTerrainSource terrainSource;
    terrainSource.SourceRevision = source.Seed + 1;
    terrainSource.Grid = inoutLayers.Grid;
    terrainSource.ElevationMetres = fields.ElevationMetres;
    QList<uint8> exclusions(positionsMesh.size(), 0);
    for (const QRectF& rectangle : source.Clearings)
    {
        // Cover every corner of a cell intersecting the protected bounds, including sub-cell routes.
        const float64 spacingX = static_cast<float64>(inoutLayers.Grid.SpacingXMetres);
        const float64 spacingZ = static_cast<float64>(inoutLayers.Grid.SpacingZMetres);
        const QRectF expanded = rectangle.adjusted(-spacingX, -spacingZ, spacingX, spacingZ);
        for (qsizetype i = 0; i < positionsMesh.size(); ++i)
        {
            if (expanded.contains(static_cast<float64>(positionsMesh[i].X), static_cast<float64>(positionsMesh[i].Z)) ==
                true)
            {
                exclusions[i] = 1;
            }
        }
    }
    procedural::BiomeDressing dressing;
    if (procedural::TryBuildHighlandDressing(terrainSource, {exclusions.constData(), count}, dressing) !=
        procedural::BiomeDressingStatus::Success)
    {
        outError =
            QStringLiteral("Highland classification failed. Check the height field and reduce the sample count.");
        return false;
    }
    for (usize plane = 0; plane < MATERIALS.GetSize(); ++plane)
    {
        qsizetype rule = 0;
        while (rule < source.Rules.size() && source.Rules[rule].MaterialId != MATERIALS[plane])
        {
            ++rule;
        }
        if (rule == source.Rules.size())
        {
            outError = QStringLiteral("Highland needs material %1. Replace a duplicate rule with this material.")
                           .arg(MATERIALS[plane]);
            return false;
        }
        for (usize i = 0; i < count; ++i)
        {
            inoutLayers.Generated.data()[static_cast<usize>(rule) * count + i] = dressing.Ground[plane * count + i];
        }
    }
    inoutLayers.WoodlandMask = CopyMask(dressing.Woodland);
    inoutLayers.ScreeMask = CopyMask(dressing.Scree);
    inoutLayers.RockMask = CopyMask(dressing.Rock);
    return true;
}
} // namespace ludus::editor
