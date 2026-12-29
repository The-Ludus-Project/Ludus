#include "internal/world_terrain_materials.h"

#include "internal/world_biome_dressing.h"

#include <ludus/foundation/base/checked_integer.hpp>
#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>

#include <QJsonArray>
#include <QJsonValue>
#include <QMap>

namespace ludus::editor
{
namespace
{
using namespace foundation;
using namespace Qt::StringLiterals;
namespace terrain = content::terrain;
namespace math = foundation::math;

constexpr qsizetype MAX_NAME_LENGTH = 64;
constexpr qsizetype RANGE_FIELDS = 3;
constexpr usize MATERIAL_COUNT = terrain_palette::SNOW;
using VisualLayers = StaticArray<terrain::TerrainMaterialRule, MATERIAL_COUNT>;

[[nodiscard]] bool ReadNumber(const QJsonValue& value, float32& outNumber)
{
    return value.isDouble() == true && math::TryConvertToFloat32(value.toDouble(), outNumber) == true;
}

[[nodiscard]] bool ReadRange(QJsonObject& inoutObject, const QString& key, terrain::TerrainMaterialRange& outRange)
{
    if (inoutObject.contains(key) == false)
    {
        return true;
    }
    const QJsonArray range = inoutObject.take(key).toArray();
    return range.size() == RANGE_FIELDS && ReadNumber(range[0], outRange.Minimum) == true &&
           ReadNumber(range[1], outRange.Maximum) == true && ReadNumber(range[2], outRange.FeatherWidth) == true &&
           outRange.Minimum <= outRange.Maximum && outRange.FeatherWidth >= 0;
}

[[nodiscard]] bool ReadRule(QJsonObject object, TerrainRuleSet& inoutRules, QString& outError)
{
    const QString name = object.take("name"_L1).toString().trimmed();
    const int32 material = object.take("material"_L1).toInt();
    if (name.isEmpty() == true || name.size() > MAX_NAME_LENGTH || inoutRules.Names.contains(name) == true ||
        material < terrain_palette::GRASS || material > terrain_palette::SNOW)
    {
        outError = QStringLiteral("Give rule %1 a unique name of 1–%2 characters and a material ID from %3 to %4.")
                       .arg(inoutRules.Names.size() + 1)
                       .arg(MAX_NAME_LENGTH)
                       .arg(terrain_palette::GRASS)
                       .arg(terrain_palette::SNOW);
        return false;
    }
    terrain::TerrainMaterialRule rule;
    rule.MaterialId = static_cast<uint16>(material);
    if (object.contains("physicalId"_L1) == true &&
        (TryIntegerCast(object.take("physicalId"_L1).toInt(), rule.PhysicalId) == false || rule.PhysicalId == 0))
    {
        outError =
            QStringLiteral("In %1 choose a positive 16-bit physicalId or omit it to leave soil unchanged.").arg(name);
        return false;
    }
    if (ReadNumber(object.take("weight"_L1), rule.Weight) == false || rule.Weight <= 0 ||
        (object.contains("variation"_L1) == true && ReadNumber(object.take("variation"_L1), rule.Variation) == false) ||
        (object.contains("facingDegrees"_L1) != object.contains("aspect"_L1)) ||
        (object.contains("aspect"_L1) == true &&
         ReadNumber(object.take("facingDegrees"_L1), rule.FacingDegrees) == false))
    {
        outError =
            QStringLiteral(
                "In %1 use a positive weight, variation from 0 to 1 and supply facingDegrees and aspect together.")
                .arg(name);
        return false;
    }
    if (ReadRange(object, "altitude"_L1, rule.ElevationMetres) == false ||
        ReadRange(object, "slope"_L1, rule.Slope) == false || ReadRange(object, "wetness"_L1, rule.Wetness) == false ||
        ReadRange(object, "aspect"_L1, rule.AspectDistanceDegrees) == false ||
        ReadRange(object, "curvature"_L1, rule.MeanCurvaturePerMetre) == false)
    {
        outError = QStringLiteral("In %1 use [minimum, maximum, feather] with ordered bounds and nonnegative feather.")
                       .arg(name);
        return false;
    }
    if (object.isEmpty() == false)
    {
        outError = QStringLiteral("Remove or correct unknown field %1 in %2.").arg(object.keys().first(), name);
        return false;
    }
    inoutRules.Names.append(name);
    inoutRules.Rules.append(rule);
    return true;
}

[[nodiscard]] QString DescribeOverflow(const TerrainMaterialLayers& layers)
{
    const uint32 columns = (layers.Grid.Columns - 1) / layers.Layout.CellsPerPatch;
    const usize samples = terrain::GetTerrainSampleCount(layers.Grid);
    const uint32 cells = layers.Layout.CellsPerPatch;
    const uint32 halo = layers.Layout.HaloSamples;
    QMap<QString, QStringList> groups;
    for (qsizetype patch = 0; patch < layers.Updates.size(); ++patch)
    {
        const terrain::TerrainPatchUpdate update = layers.Updates[patch];
        if (update.HasOverflow == false)
        {
            continue;
        }
        // Limit the repair advice to rules that actually contributed here. An ID may have unrelated rules
        // on another mountain, or enter this footprint only through paint.
        const uint32 firstX = static_cast<uint32>(patch % columns) * cells;
        const uint32 firstZ = static_cast<uint32>(patch / columns) * cells;
        const auto hasContribution = [&](usize rule, usize layer) {
            for (uint32 z = firstZ > halo ? firstZ - halo : 0; z <= firstZ + cells + halo && z < layers.Grid.Rows; ++z)
            {
                for (uint32 x = firstX > halo ? firstX - halo : 0;
                     x <= firstX + cells + halo && x < layers.Grid.Columns;
                     ++x)
                {
                    const usize sample = static_cast<usize>(z) * layers.Grid.Columns + x;
                    if (layers.Generated.constData()[rule * samples + sample] > 0 &&
                        layers.Composed.constData()[layer * samples + sample] > 0)
                    {
                        return true;
                    }
                }
            }
            return false;
        };
        QStringList materials;
        for (usize layer = 0; layer < MATERIAL_COUNT; ++layer)
        {
            if ((update.ActiveRules & (1U << layer)) == 0)
            {
                continue;
            }
            QStringList names;
            for (qsizetype i = 0; i < layers.Source.Rules.size(); ++i)
            {
                if (layers.Source.Rules[i].MaterialId == layer + 1 &&
                    hasContribution(static_cast<usize>(i), layer) == true)
                {
                    names.append(layers.Source.Names[i]);
                }
            }
            materials.append(QStringLiteral("%1 (%2)").arg(layer + 1).arg(
                names.isEmpty() == true ? QStringLiteral("paint") : names.join(", "_L1)));
        }
        groups[materials.join(", "_L1)].append(QStringLiteral("(%1,%2)").arg(patch % columns).arg(patch / columns));
    }
    QStringList patches;
    for (QMap<QString, QStringList>::const_iterator group = groups.constBegin(); group != groups.constEnd(); ++group)
    {
        patches.append(group.value().join(u' ') + u' ' + group.key());
    }
    return QStringLiteral("Only four materials fit a patch and its halo. Narrow a named rule or undo the paint in "
                          "these patches: %1.")
        .arg(patches.join("; "_L1));
}

[[nodiscard]] bool
RefreshPages(TerrainMaterialLayers& inoutLayers, const TerrainMaterialLayers& previous, QString& outError)
{
    const terrain::TerrainFieldGrid& grid = inoutLayers.Grid;
    VisualLayers materials{};
    for (usize layer = 0; layer < MATERIAL_COUNT; ++layer)
    {
        materials[layer].MaterialId = static_cast<uint16>(layer + 1);
    }
    uint32 columns = 0;
    uint32 rows = 0;
    LUDUS_REQUIRE(terrain::TryGetTerrainPatchCounts(grid, inoutLayers.Layout, columns, rows) == true);
    const usize pages = static_cast<usize>(columns) * rows;
    const usize count = pages * terrain::GetTerrainPatchSampleCount(inoutLayers.Layout);
    BorrowedView<const float32> previousWeights;
    if (previous.Palettes.isEmpty() == false && previous.Grid.Columns == grid.Columns &&
        previous.Grid.Rows == grid.Rows && previous.Layout.CellsPerPatch == inoutLayers.Layout.CellsPerPatch &&
        previous.Grid.SpacingXMetres == grid.SpacingXMetres && previous.Grid.SpacingZMetres == grid.SpacingZMetres)
    {
        inoutLayers.Palettes = previous.Palettes;
        inoutLayers.Weights = previous.Weights;
        previousWeights = {previous.Composed.constData(), static_cast<usize>(previous.Composed.size())};
    }
    else
    {
        inoutLayers.Palettes.resize(static_cast<qsizetype>(pages));
        inoutLayers.Weights.resize(static_cast<qsizetype>(count));
    }
    inoutLayers.Updates.resize(static_cast<qsizetype>(pages));
    terrain::TerrainPaletteSummary summary;
    const terrain::TerrainMaterialStatus status = terrain::TryRefreshTerrainPatchPalettes(
        grid,
        inoutLayers.Layout,
        {materials.GetData(), MATERIAL_COUNT},
        {inoutLayers.Composed.constData(), static_cast<usize>(inoutLayers.Composed.size())},
        previousWeights,
        {inoutLayers.Palettes.data(), pages},
        {inoutLayers.Weights.data(), count},
        {inoutLayers.Updates.data(), pages},
        summary);
    if (status != terrain::TerrainMaterialStatus::Success)
    {
        outError = status == terrain::TerrainMaterialStatus::PaletteOverflow
                       ? DescribeOverflow(inoutLayers)
                       : QStringLiteral("Could not cook terrain weights. Check rule ranges and refresh the draft.");
        return false;
    }
    return true;
}
} // namespace

bool ReadTerrainRules(const QJsonObject& recipe, TerrainRuleSet& outRules, QString& outError)
{
    TerrainRuleSet result;
    if (recipe.contains(TERRAIN_RULES_FIELD) == true)
    {
        QJsonObject source = recipe.value(TERRAIN_RULES_FIELD).toObject();
        if (source.contains("highland"_L1) == true &&
            ReadHighlandClearings(source.take("highland"_L1), result, outError) == false)
        {
            return false;
        }
        const int32 seed = source.value("seed"_L1).toInt(-1);
        const QJsonArray rules = source.value("rules"_L1).toArray();
        if (source.size() != 2 || seed < 0 || rules.isEmpty() == true ||
            static_cast<usize>(rules.size()) > terrain::MAX_TERRAIN_MATERIAL_RULES)
        {
            outError = QStringLiteral("Supply a nonnegative 32-bit signed seed and 1–%1 material rules.")
                           .arg(terrain::MAX_TERRAIN_MATERIAL_RULES);
            return false;
        }
        result.Seed = static_cast<uint64>(seed);
        for (const QJsonValue value : rules)
        {
            if (ReadRule(value.toObject(), result, outError) == false)
            {
                return false;
            }
        }
        const terrain::TerrainMaterialValidation validation =
            terrain::ValidateTerrainMaterialRules({result.Rules.constData(), static_cast<usize>(result.Rules.size())});
        if (validation.Status != terrain::TerrainMaterialStatus::Success)
        {
            outError = QStringLiteral("In %1 set variation to 0–1 and facingDegrees to at least 0 and below 360.")
                           .arg(result.Names[static_cast<qsizetype>(validation.Index)]);
            return false;
        }
    }
    outRules = Move(result);
    return true;
}

bool CookTerrainMaterials(const TerrainRuleSet& source,
                          const terrain::TerrainFieldGrid& grid,
                          uint32 cellsPerPage,
                          const QList<TerrainStroke>& paint,
                          const QList<math::Vector3>& positionsMesh,
                          const terrain::TerrainMaterialFields& fields,
                          TerrainMaterialLayers& inoutLayers,
                          QString& outError)
{
    const usize samples = terrain::GetTerrainSampleCount(grid);
    const bool hasRules = source.Names.isEmpty() == false;
    TerrainMaterialLayers layers;
    layers.Grid = grid;
    layers.Layout.CellsPerPatch = cellsPerPage;
    layers.Source = source;
    terrain::TerrainMaterialFields inputs = fields;
    QList<terrain::TerrainAspectSample> aspect;
    QList<terrain::TerrainCurvatureSample> curvature;
    if (hasRules == true)
    {
        aspect.resize(static_cast<qsizetype>(samples));
        curvature.resize(static_cast<qsizetype>(samples));
        if (terrain::TryComputeTerrainAspect(grid, fields.ElevationMetres, {}, {aspect.data(), samples}) !=
                terrain::TerrainFieldStatus::Success ||
            terrain::TryComputeTerrainCurvature(grid, fields.ElevationMetres, {}, {curvature.data(), samples}) !=
                terrain::TerrainFieldStatus::Success)
        {
            outError = QStringLiteral("Could not derive aspect or curvature. Check the sample spacing and heights.");
            return false;
        }
        inputs.Aspect = {aspect.constData(), samples};
        inputs.Curvature = {curvature.constData(), samples};
        inputs.Seed = source.Seed;
        layers.PhysicalIds.fill(0, static_cast<qsizetype>(samples));
    }
    const usize count = static_cast<usize>(source.Rules.size());
    layers.Generated.resize(source.Rules.size() * static_cast<qsizetype>(samples));
    terrain::TerrainMaterialWeightSummary summary;
    if (terrain::TryEvaluateTerrainMaterialWeights(
            grid,
            {source.Rules.constData(), count},
            inputs,
            {layers.Generated.data(), count * samples},
            summary,
            {layers.PhysicalIds.data(), static_cast<usize>(layers.PhysicalIds.size())}) !=
        terrain::TerrainMaterialStatus::Success)
    {
        outError = QStringLiteral("Check material rule weights, ranges and the terrain elevation field.");
        return false;
    }
    if (source.HasHighland == true && DressHighlandGround(positionsMesh, fields, layers, outError) == false)
    {
        return false;
    }
    // Merge rules by ID before applying any stroke, including paint for an ID with no rule.
    layers.Composed.fill(0, static_cast<qsizetype>(MATERIAL_COUNT) * static_cast<qsizetype>(samples));
    for (usize rule = 0; rule < count; ++rule)
    {
        const usize layer = source.Rules[static_cast<qsizetype>(rule)].MaterialId - 1U;
        for (usize sample = 0; sample < samples; ++sample)
        {
            layers.Composed.data()[layer * samples + sample] += layers.Generated.constData()[rule * samples + sample];
        }
    }
    for (const TerrainStroke& stroke : paint)
    {
        for (usize sample = 0; sample < samples; ++sample)
        {
            const math::Vector3 positionMesh = positionsMesh[static_cast<qsizetype>(sample)];
            const float32 opacity = stroke.Value * ComputeTerrainStrokeWeight(stroke, {positionMesh.X, positionMesh.Z});
            if (opacity == 0)
            {
                continue;
            }
            for (usize layer = 0; layer < MATERIAL_COUNT; ++layer)
            {
                float32& weight = layers.Composed.data()[layer * samples + sample];
                weight = math::Lerp(weight, layer + 1 == stroke.MaterialId ? 1.0F : 0.0F, opacity);
            }
        }
    }
    if (hasRules == true && RefreshPages(layers, inoutLayers, outError) == false)
    {
        return false;
    }
    inoutLayers = Move(layers);
    return true;
}

TerrainMaterialSample GetTerrainMaterialSample(const TerrainMaterialLayers& layers, usize sample)
{
    const uint32 cells = layers.Layout.CellsPerPatch;
    const uint32 columns = (layers.Grid.Columns - 1) / cells;
    const uint32 rows = (layers.Grid.Rows - 1) / cells;
    const uint32 x = static_cast<uint32>(sample % layers.Grid.Columns);
    const uint32 z = static_cast<uint32>(sample / layers.Grid.Columns);
    const uint32 column = math::Min(x / cells, columns - 1);
    const uint32 row = math::Min(z / cells, rows - 1);
    const uint32 patch = row * columns + column;
    const usize index = patch * terrain::GetTerrainPatchSampleCount(layers.Layout) +
                        static_cast<usize>(z - row * cells) * (cells + 1) + (x - column * cells);
    return {layers.Palettes[patch], layers.Weights[static_cast<qsizetype>(index)]};
}

QString DescribeTerrainMaterialSample(const TerrainMaterialLayers& layers, math::Vector2 positionMesh)
{
    if (layers.Weights.isEmpty() == true)
    {
        return QStringLiteral("Enable material rules and apply the draft before picking weights.");
    }
    const auto nearest = [](float32 position, float32 spacing, uint32 size) {
        const float32 centre = static_cast<float32>(size - 1) * 0.5F;
        return static_cast<uint32>(
            math::Clamp(position / spacing + centre + 0.5F, 0.0F, static_cast<float32>(size - 1)));
    };
    const uint32 x = nearest(positionMesh.X, layers.Grid.SpacingXMetres, layers.Grid.Columns);
    const uint32 z = nearest(positionMesh.Y, layers.Grid.SpacingZMetres, layers.Grid.Rows);
    const usize sample = static_cast<usize>(z) * layers.Grid.Columns + x;
    const usize samples = terrain::GetTerrainSampleCount(layers.Grid);
    const TerrainMaterialSample result = GetTerrainMaterialSample(layers, sample);
    QStringList lines{QStringLiteral("Grid (%1, %2) · rules before paint").arg(x).arg(z)};
    for (qsizetype i = 0; i < layers.Source.Rules.size(); ++i)
    {
        const float32 value = layers.Generated.constData()[static_cast<usize>(i) * samples + sample];
        if (value > 0)
        {
            lines.append(QStringLiteral("%1 → ID %2: %3")
                             .arg(layers.Source.Names[i])
                             .arg(layers.Source.Rules[i].MaterialId)
                             .arg(static_cast<float64>(value)));
        }
    }
    lines.append(QStringLiteral("After paint (out of %1)").arg(terrain::TERRAIN_MATERIAL_WEIGHT_ONE));
    for (usize channel = 0; channel < result.Palette.Count; ++channel)
    {
        lines.append(
            QStringLiteral("ID %1: %2").arg(result.Palette.MaterialIds[channel]).arg(result.Weights.Channels[channel]));
    }
    if (layers.PhysicalIds.constData()[sample] != 0)
    {
        lines.append(QStringLiteral("Physical ID %1").arg(layers.PhysicalIds.constData()[sample]));
    }
    return lines.join(u'\n');
}
} // namespace ludus::editor
