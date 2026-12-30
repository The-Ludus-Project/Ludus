#include "internal/world_foliage.h"

#include "internal/world_foliage_species.h"
#include "internal/world_terrain.h"

#include <ludus/content/foliage_format/limits.h>
#include <ludus/content/foliage_format/lufol.h>
#include <ludus/foundation/math/scalar.hpp>

#include <QJsonArray>
#include <QJsonValue>

#include <limits>

namespace ludus::editor
{
namespace
{
namespace math = foundation::math;
namespace foliage_cook = content::foliage_cook;
namespace foliage_format = content::foliage_format;
using foundation::float32;
using foundation::float64;
using foundation::int32;
using foundation::Move;
using foundation::uint16;
using foundation::uint32;
using foundation::uint64;

constexpr QLatin1StringView DOMAIN_FIELD("domain");
constexpr QLatin1StringView SPACING_FIELD("spacing");
constexpr QLatin1StringView COLUMNS_FIELD("columns");
constexpr QLatin1StringView ROWS_FIELD("rows");
constexpr QLatin1StringView LAYERS_FIELD("layers");
constexpr QLatin1StringView REMOVALS_FIELD("removed");
constexpr QLatin1StringView ID_FIELD("id");
constexpr QLatin1StringView SPECIES_FIELD("species");
constexpr QLatin1StringView CELL_FIELD("cell");
constexpr QLatin1StringView SLOTS_FIELD("slots");
constexpr QLatin1StringView SEED_FIELD("seed");
constexpr QLatin1StringView DENSITY_FIELD("density");
constexpr QLatin1StringView RISE_FIELD("maximumRise");
constexpr QLatin1StringView COVERAGE_FIELD("coverage");
constexpr QLatin1StringView STROKES_FIELD("strokes");
constexpr QLatin1StringView RADIUS_FIELD("radius");
constexpr QLatin1StringView POINTS_FIELD("points");
constexpr QLatin1StringView AMOUNT_FIELD("amount");
constexpr QLatin1StringView KIND_FIELD("kind");
constexpr QLatin1StringView CLEAR_KIND("clear");
constexpr QLatin1StringView DENSITY_KIND("density");
constexpr QLatin1StringView REPLANT_KIND("replant");
constexpr qsizetype PAYLOAD_FIELDS = 6;
constexpr qsizetype LAYER_FIELDS = 9;
constexpr qsizetype STROKE_FIELDS = 4;
/// Entries of a saved removal: layer, cell X, cell Z and slot.
constexpr qsizetype REMOVAL_ENTRIES = 4;
constexpr qsizetype REMOVAL_SLOT_ENTRY = 3;
constexpr int32 HEXADECIMAL = 16;

[[nodiscard]] bool ReadNumber(const QJsonValue& value, float64 minimum, float64 maximum, float32& outNumber)
{
    if (value.isDouble() == false || (value.toDouble() >= minimum && value.toDouble() <= maximum) == false)
    {
        return false;
    }
    outNumber = static_cast<float32>(value.toDouble());
    return true;
}
/// Read an integral JSON number within an inclusive range.
template <typename IntegerType>
[[nodiscard]] bool ReadInteger(const QJsonValue& value, float64 minimum, float64 maximum, IntegerType& outNumber)
{
    const float64 number = value.toDouble();
    if (value.isDouble() == false || (number >= minimum && number <= maximum) == false || math::Floor(number) != number)
    {
        return false;
    }
    outNumber = static_cast<IntegerType>(number);
    return true;
}

[[nodiscard]] bool ReadStroke(const QJsonValue& value, math::Vector2 halfExtentMesh, WorldFoliageStroke& outStroke)
{
    const QJsonObject saved = value.toObject();
    const QString kind = saved.value(KIND_FIELD).toString();
    const QJsonArray points = saved.value(POINTS_FIELD).toArray();
    if (saved.size() != STROKE_FIELDS || (kind != CLEAR_KIND && kind != DENSITY_KIND && kind != REPLANT_KIND) ||
        ReadNumber(saved.value(RADIUS_FIELD),
                   MIN_TERRAIN_BRUSH_RADIUS_METRES,
                   MAX_TERRAIN_BRUSH_RADIUS_METRES,
                   outStroke.Shape.Radius) == false ||
        ReadNumber(saved.value(AMOUNT_FIELD), 0, 1, outStroke.Shape.Value) == false || points.isEmpty() == true ||
        points.size() > MAX_TERRAIN_STROKE_POINTS)
    {
        return false;
    }
    outStroke.Kind = kind == CLEAR_KIND ? WorldFoliageStrokeKind::Clear : WorldFoliageStrokeKind::Density;
    outStroke.ShouldReplant = kind == REPLANT_KIND;
    outStroke.Shape.PointsMesh.reserve(points.size());
    for (const QJsonValue point : points)
    {
        const QJsonArray pair = point.toArray();
        math::Vector2 positionMesh;
        if (pair.size() != 2 ||
            ReadNumber(pair[0],
                       static_cast<float64>(-halfExtentMesh.X),
                       static_cast<float64>(halfExtentMesh.X),
                       positionMesh.X) == false ||
            ReadNumber(pair[1],
                       static_cast<float64>(-halfExtentMesh.Y),
                       static_cast<float64>(halfExtentMesh.Y),
                       positionMesh.Y) == false)
        {
            return false;
        }
        outStroke.Shape.PointsMesh.append(positionMesh);
    }
    return true;
}

[[nodiscard]] QJsonObject WriteStroke(const WorldFoliageStroke& stroke)
{
    QJsonArray points;
    for (const math::Vector2 positionMesh : stroke.Shape.PointsMesh)
    {
        points.append(QJsonArray{static_cast<float64>(positionMesh.X), static_cast<float64>(positionMesh.Y)});
    }
    const QLatin1StringView kind = stroke.Kind == WorldFoliageStrokeKind::Clear ? CLEAR_KIND
                                   : stroke.ShouldReplant == true               ? REPLANT_KIND
                                                                                : DENSITY_KIND;
    return {{RADIUS_FIELD, static_cast<float64>(stroke.Shape.Radius)},
            {POINTS_FIELD, points},
            {AMOUNT_FIELD, static_cast<float64>(stroke.Shape.Value)},
            {KIND_FIELD, QString(kind)}};
}

/// Whether a cell edge is a power of two that divides a page.
[[nodiscard]] bool IsCellAdmitted(uint32 cellUnits) noexcept
{
    return cellUnits != 0 && cellUnits <= WORLD_FOLIAGE_PAGE_UNITS && WORLD_FOLIAGE_PAGE_UNITS % cellUnits == 0;
}

[[nodiscard]] bool
ReadLayer(const QJsonValue& value, math::Vector2 halfExtentMesh, WorldFoliageLayer& outLayer, QString& outError)
{
    const QJsonObject saved = value.toObject();
    if (ReadInteger(saved.value(SPECIES_FIELD), 1, std::numeric_limits<uint32>::max(), outLayer.SpeciesKey) == false ||
        FindWorldFoliageSpeciesOrNull(outLayer.SpeciesKey) == nullptr)
    {
        outError = QStringLiteral("This editor has no plant species %1 for layer %2 on any patch. Open the World in a "
                                  "newer editor, or undo the change that added the layer.")
                       .arg(saved.value(SPECIES_FIELD).toVariant().toString())
                       .arg(saved.value(ID_FIELD).toVariant().toString());
        return false;
    }
    if (saved.size() != LAYER_FIELDS ||
        ReadInteger(saved.value(ID_FIELD), 1, std::numeric_limits<uint16>::max() - 1, outLayer.Id) == false ||
        ReadInteger(saved.value(CELL_FIELD), 1, WORLD_FOLIAGE_PAGE_UNITS, outLayer.CellUnits) == false ||
        IsCellAdmitted(outLayer.CellUnits) == false ||
        ReadInteger(saved.value(SLOTS_FIELD), 1, foliage_format::MAX_SLOTS_PER_CELL, outLayer.SlotsPerCell) == false ||
        ReadInteger(saved.value(SEED_FIELD), 0, std::numeric_limits<int32>::max(), outLayer.Seed) == false)
    {
        outError = QStringLiteral("A foliage layer's lattice is invalid. Undo the change that damaged it.");
        return false;
    }
    const QString name = GetWorldFoliageLayerName(outLayer);
    if (ReadNumber(saved.value(DENSITY_FIELD), 0, MAX_WORLD_FOLIAGE_DENSITY, outLayer.Density) == false ||
        ReadNumber(saved.value(RISE_FIELD), 0, MAX_WORLD_FOLIAGE_RISE, outLayer.MaximumRise) == false ||
        ReadNumber(saved.value(COVERAGE_FIELD), 0, 1, outLayer.Coverage) == false)
    {
        outError = QStringLiteral("%1: set Density from 0 to %2 plants/m², Steepest ground from 0 to %3 and Coverage "
                                  "from 0 to 1.")
                       .arg(name)
                       .arg(MAX_WORLD_FOLIAGE_DENSITY)
                       .arg(MAX_WORLD_FOLIAGE_RISE);
        return false;
    }
    const QJsonArray strokes = saved.value(STROKES_FIELD).toArray();
    if (saved.value(STROKES_FIELD).isArray() == false || strokes.size() > MAX_WORLD_FOLIAGE_STROKES)
    {
        outError = QStringLiteral("%1 holds %2 strokes and the limit is %3. Undo a stroke, or raise Coverage and clear "
                                  "the ground that should stay free.")
                       .arg(name)
                       .arg(strokes.size())
                       .arg(MAX_WORLD_FOLIAGE_STROKES);
        return false;
    }
    for (const QJsonValue stroke : strokes)
    {
        WorldFoliageStroke read;
        if (ReadStroke(stroke, halfExtentMesh, read) == false)
        {
            outError = QStringLiteral("%1: keep the centre of stroke %2 inside the terrain, its radius from %3 to %4 m "
                                      "and its amount from 0 to 1.")
                           .arg(name)
                           .arg(outLayer.Strokes.size() + 1)
                           .arg(MIN_TERRAIN_BRUSH_RADIUS_METRES)
                           .arg(MAX_TERRAIN_BRUSH_RADIUS_METRES);
            return false;
        }
        outLayer.Strokes.append(Move(read));
    }
    return true;
}

[[nodiscard]] bool ReadLattice(const QJsonObject& saved, WorldFoliageLattice& outLattice)
{
    bool isHexadecimal = false;
    outLattice.DomainId = saved.value(DOMAIN_FIELD).toString().toULongLong(&isHexadecimal, HEXADECIMAL);
    return isHexadecimal == true && outLattice.DomainId != 0 &&
           ReadNumber(saved.value(SPACING_FIELD),
                      static_cast<float64>(std::numeric_limits<float32>::min()),
                      static_cast<float64>(std::numeric_limits<float32>::max()),
                      outLattice.SpacingMetres) == true &&
           ReadInteger(saved.value(COLUMNS_FIELD), 2, std::numeric_limits<uint16>::max(), outLattice.Columns) == true &&
           ReadInteger(saved.value(ROWS_FIELD), 2, std::numeric_limits<uint16>::max(), outLattice.Rows) == true;
}

[[nodiscard]] bool ReadRemovals(const QJsonValue& value, WorldFoliageSettings& inoutSettings)
{
    const QJsonArray saved = value.toArray();
    if (value.isArray() == false || saved.size() > MAX_WORLD_FOLIAGE_REMOVALS)
    {
        return false;
    }
    for (const QJsonValue entry : saved)
    {
        const QJsonArray fields = entry.toArray();
        constexpr float64 MINIMUM_CELL = std::numeric_limits<int32>::min();
        constexpr float64 MAXIMUM_CELL = std::numeric_limits<int32>::max();
        foliage_cook::FoliageCandidateKey key;
        if (fields.size() != REMOVAL_ENTRIES ||
            ReadInteger(fields[0], 1, std::numeric_limits<uint16>::max(), key.Layer) == false ||
            ReadInteger(fields[1], MINIMUM_CELL, MAXIMUM_CELL, key.CellX) == false ||
            ReadInteger(fields[2], MINIMUM_CELL, MAXIMUM_CELL, key.CellZ) == false ||
            ReadInteger(fields[REMOVAL_SLOT_ENTRY], 0, foliage_format::MAX_SLOTS_PER_CELL - 1, key.Slot) == false ||
            (inoutSettings.Removals.isEmpty() == false &&
             foliage_cook::IsFoliageKeyBefore(inoutSettings.Removals.last(), key) == false))
        {
            return false;
        }
        inoutSettings.Removals.append(key);
    }
    return true;
}

[[nodiscard]] qsizetype FindLayer(const WorldFoliageSettings& settings, uint16 layerId)
{
    for (qsizetype index = 0; index < settings.Layers.size(); ++index)
    {
        if (settings.Layers[index].Id == layerId)
        {
            return index;
        }
    }
    return -1;
}

/// Power-of-two cell edge nearest to a species' preferred size.
[[nodiscard]] uint32 ChooseCellUnits(float32 cellMetres, float32 spacingMetres) noexcept
{
    const float64 preferred = static_cast<float64>(cellMetres) / static_cast<float64>(spacingMetres) *
                              foliage_format::LATTICE_UNITS_PER_TERRAIN_SAMPLE;
    uint32 cellUnits = 1;
    // Compare with the geometric mean of the two neighbouring sizes.
    while (cellUnits < WORLD_FOLIAGE_PAGE_UNITS && static_cast<float64>(cellUnits) * math::Sqrt(2.0) < preferred)
    {
        cellUnits *= 2;
    }
    return cellUnits;
}
} // namespace

bool ReadWorldFoliage(const QJsonObject& recipe, WorldFoliageSettings& outSettings, QString& outError)
{
    WorldFoliageSettings settings;
    if (recipe.contains(TERRAIN_FOLIAGE_FIELD) == false)
    {
        outSettings = Move(settings);
        return true;
    }
    const QJsonObject saved = recipe.value(TERRAIN_FOLIAGE_FIELD).toObject();
    const QJsonArray layers = saved.value(LAYERS_FIELD).toArray();
    if (saved.size() != PAYLOAD_FIELDS || ReadLattice(saved, settings.Lattice) == false || layers.isEmpty() == true ||
        layers.size() > MAX_WORLD_FOLIAGE_LAYERS)
    {
        outError = QStringLiteral("The terrain's foliage needs a lattice and 1 to %1 layers. Undo the change that "
                                  "damaged it.")
                       .arg(MAX_WORLD_FOLIAGE_LAYERS);
        return false;
    }
    const math::Vector2 halfExtentMesh{static_cast<float32>(recipe.value(QStringLiteral("width")).toDouble() * 0.5),
                                       static_cast<float32>(recipe.value(QStringLiteral("depth")).toDouble() * 0.5)};
    for (const QJsonValue value : layers)
    {
        WorldFoliageLayer layer;
        if (ReadLayer(value, halfExtentMesh, layer, outError) == false)
        {
            return false;
        }
        if (settings.Layers.isEmpty() == false && settings.Layers.last().Id >= layer.Id)
        {
            outError = QStringLiteral("Foliage layers must keep ascending IDs. Undo the change that damaged them.");
            return false;
        }
        settings.Layers.append(Move(layer));
    }
    if (ReadRemovals(saved.value(REMOVALS_FIELD), settings) == false)
    {
        outError = QStringLiteral("Keep at most %1 removed plants. Restore one, or clear the ground with an Erase "
                                  "stroke instead.")
                       .arg(MAX_WORLD_FOLIAGE_REMOVALS);
        return false;
    }
    outSettings = Move(settings);
    return true;
}

void WriteWorldFoliage(const WorldFoliageSettings& settings, QJsonObject& inoutRecipe)
{
    if (settings.Layers.isEmpty() == true)
    {
        inoutRecipe.remove(TERRAIN_FOLIAGE_FIELD);
        SetTerrainRecipeVersion(inoutRecipe);
        return;
    }
    QJsonArray layers;
    for (const WorldFoliageLayer& layer : settings.Layers)
    {
        QJsonArray strokes;
        for (const WorldFoliageStroke& stroke : layer.Strokes)
        {
            strokes.append(WriteStroke(stroke));
        }
        layers.append(QJsonObject{{ID_FIELD, layer.Id},
                                  {SPECIES_FIELD, static_cast<qint64>(layer.SpeciesKey)},
                                  {CELL_FIELD, static_cast<qint64>(layer.CellUnits)},
                                  {SLOTS_FIELD, layer.SlotsPerCell},
                                  {SEED_FIELD, layer.Seed},
                                  {DENSITY_FIELD, static_cast<float64>(layer.Density)},
                                  {RISE_FIELD, static_cast<float64>(layer.MaximumRise)},
                                  {COVERAGE_FIELD, static_cast<float64>(layer.Coverage)},
                                  {STROKES_FIELD, strokes}});
    }
    QJsonArray removals;
    for (const foliage_cook::FoliageCandidateKey& key : settings.Removals)
    {
        removals.append(QJsonArray{key.Layer, key.CellX, key.CellZ, key.Slot});
    }
    inoutRecipe.insert(TERRAIN_FOLIAGE_FIELD,
                       QJsonObject{{DOMAIN_FIELD, QString::number(settings.Lattice.DomainId, HEXADECIMAL)},
                                   {SPACING_FIELD, static_cast<float64>(settings.Lattice.SpacingMetres)},
                                   {COLUMNS_FIELD, static_cast<qint64>(settings.Lattice.Columns)},
                                   {ROWS_FIELD, static_cast<qint64>(settings.Lattice.Rows)},
                                   {LAYERS_FIELD, layers},
                                   {REMOVALS_FIELD, removals}});
    SetTerrainRecipeVersion(inoutRecipe);
}

bool AddWorldFoliageLayer(const content::terrain::TerrainFieldGrid& grid,
                          uint64 speciesKey,
                          uint64 domainId,
                          WorldFoliageSettings& inoutSettings,
                          uint16& outLayerId,
                          QString& outError)
{
    const WorldFoliageSpecies* speciesOrNull = FindWorldFoliageSpeciesOrNull(speciesKey);
    if (speciesOrNull == nullptr || domainId == 0 || grid.SpacingXMetres <= 0)
    {
        outError = QStringLiteral("Choose a plant and wait for the terrain preview, then add the layer again.");
        return false;
    }
    if (inoutSettings.Layers.size() == MAX_WORLD_FOLIAGE_LAYERS)
    {
        outError = QStringLiteral("A terrain holds at most %1 foliage layers. Remove one before adding another.")
                       .arg(MAX_WORLD_FOLIAGE_LAYERS);
        return false;
    }
    if (inoutSettings.Layers.isEmpty() == true)
    {
        inoutSettings.Lattice =
        {
            .DomainId = domainId,
            .SpacingMetres = grid.SpacingXMetres,
            .Columns = grid.Columns,
            .Rows = grid.Rows,
        };
        inoutSettings.Removals.clear();
    }
    WorldFoliageLayer layer;
    layer.Id = static_cast<uint16>(inoutSettings.Layers.isEmpty() == true ? 1 : inoutSettings.Layers.last().Id + 1);
    layer.SpeciesKey = speciesKey;
    layer.CellUnits = ChooseCellUnits(speciesOrNull->CellMetres, inoutSettings.Lattice.SpacingMetres);
    layer.SlotsPerCell = speciesOrNull->SlotsPerCell;
    // The layer ID already separates the layers' random addresses.
    layer.Seed = static_cast<int32>(speciesKey);
    layer.MaximumRise = speciesOrNull->DefaultMaximumRise;
    layer.Density =
        static_cast<float32>(math::Min(static_cast<float64>(speciesOrNull->DefaultDensity),
                                       GetWorldFoliageDensityLimit(layer, inoutSettings.Lattice.SpacingMetres)));
    outLayerId = layer.Id;
    inoutSettings.Layers.append(Move(layer));
    return true;
}

bool RemoveWorldFoliageLayer(uint16 layerId, WorldFoliageSettings& inoutSettings)
{
    const qsizetype index = FindLayer(inoutSettings, layerId);
    if (index < 0)
    {
        return false;
    }
    inoutSettings.Layers.removeAt(index);
    inoutSettings.Removals.removeIf([&](const foliage_cook::FoliageCandidateKey& key) { return key.Layer == layerId; });
    return true;
}

bool AppendWorldFoliageStroke(uint16 layerId,
                              const WorldFoliageStroke& stroke,
                              QJsonObject& inoutRecipe,
                              QString& outError)
{
    WorldFoliageSettings settings;
    if (ReadWorldFoliage(inoutRecipe, settings, outError) == false)
    {
        return false;
    }
    const qsizetype index = FindLayer(settings, layerId);
    if (index < 0)
    {
        outError = QStringLiteral("Select a foliage layer before painting.");
        return false;
    }
    // Append to the stored array, so the layer's saved numbers and every other layer stay byte for byte the same.
    QJsonObject recipe = inoutRecipe;
    QJsonObject saved = recipe.value(TERRAIN_FOLIAGE_FIELD).toObject();
    QJsonArray layers = saved.value(LAYERS_FIELD).toArray();
    QJsonObject layer = layers[index].toObject();
    QJsonArray strokes = layer.value(STROKES_FIELD).toArray();
    strokes.append(WriteStroke(stroke));
    layer.insert(STROKES_FIELD, strokes);
    layers.replace(index, layer);
    saved.insert(LAYERS_FIELD, layers);
    recipe.insert(TERRAIN_FOLIAGE_FIELD, saved);
    if (ReadWorldFoliage(recipe, settings, outError) == false)
    {
        return false;
    }
    inoutRecipe = Move(recipe);
    return true;
}

bool SetWorldFoliageRemoval(const foliage_cook::FoliageCandidateKey& key,
                            bool isRemoved,
                            WorldFoliageSettings& inoutSettings,
                            QString& outError)
{
    qsizetype position = 0;
    while (position < inoutSettings.Removals.size() &&
           foliage_cook::IsFoliageKeyBefore(inoutSettings.Removals[position], key) == true)
    {
        ++position;
    }
    const bool hasKey = position < inoutSettings.Removals.size() && inoutSettings.Removals[position] == key;
    if (hasKey == isRemoved)
    {
        return true;
    }
    if (isRemoved == false)
    {
        inoutSettings.Removals.removeAt(position);
        return true;
    }
    if (inoutSettings.Removals.size() == MAX_WORLD_FOLIAGE_REMOVALS)
    {
        outError = QStringLiteral("A terrain keeps at most %1 removed plants. Restore one, or clear the ground with an "
                                  "Erase stroke instead.")
                       .arg(MAX_WORLD_FOLIAGE_REMOVALS);
        return false;
    }
    inoutSettings.Removals.insert(position, key);
    return true;
}

qsizetype RemoveClippedWorldFoliage(const QJsonObject& previous, QJsonObject& inoutRecipe)
{
    const auto getExtent = [](const QJsonObject& recipe, const QString& field) {
        return recipe.value(field).toDouble();
    };
    const float64 halfWidth = getExtent(inoutRecipe, QStringLiteral("width")) * 0.5;
    const float64 halfDepth = getExtent(inoutRecipe, QStringLiteral("depth")) * 0.5;
    if (inoutRecipe.contains(TERRAIN_FOLIAGE_FIELD) == false ||
        (halfWidth >= getExtent(previous, QStringLiteral("width")) * 0.5 &&
         halfDepth >= getExtent(previous, QStringLiteral("depth")) * 0.5))
    {
        return 0;
    }
    QJsonObject saved = inoutRecipe.value(TERRAIN_FOLIAGE_FIELD).toObject();
    QJsonArray layers = saved.value(LAYERS_FIELD).toArray();
    qsizetype removed = 0;
    for (qsizetype index = 0; index < layers.size(); ++index)
    {
        QJsonObject layer = layers[index].toObject();
        QJsonArray retained;
        const QJsonArray strokes = layer.value(STROKES_FIELD).toArray();
        for (const QJsonValue stroke : strokes)
        {
            bool isInside = true;
            for (const QJsonValue point : stroke.toObject().value(POINTS_FIELD).toArray())
            {
                const QJsonArray pair = point.toArray();
                isInside = isInside == true && math::Abs(pair[0].toDouble()) <= halfWidth &&
                           math::Abs(pair[1].toDouble()) <= halfDepth;
            }
            if (isInside == true)
            {
                retained.append(stroke);
            }
        }
        removed += strokes.size() - retained.size();
        layer.insert(STROKES_FIELD, retained);
        layers.replace(index, layer);
    }
    if (removed != 0)
    {
        saved.insert(LAYERS_FIELD, layers);
        inoutRecipe.insert(TERRAIN_FOLIAGE_FIELD, saved);
    }
    return removed;
}

float64 GetWorldFoliageDensityLimit(const WorldFoliageLayer& layer, float32 sampleMetres) noexcept
{
    const float64 cellMetres = static_cast<float64>(layer.CellUnits) * static_cast<float64>(sampleMetres) /
                               foliage_format::LATTICE_UNITS_PER_TERRAIN_SAMPLE;
    return math::Min(static_cast<float64>(layer.SlotsPerCell) / (cellMetres * cellMetres), MAX_WORLD_FOLIAGE_DENSITY);
}

bool IsWorldFoliageLatticeCompatible(const WorldFoliageLattice& lattice,
                                     const content::terrain::TerrainFieldGrid& grid) noexcept
{
    // The lattice origin is the centre sample. An odd change of the sample count moves that sample by half a cell.
    return lattice.SpacingMetres == grid.SpacingXMetres && lattice.SpacingMetres == grid.SpacingZMetres &&
           lattice.Columns % 2 == grid.Columns % 2 && lattice.Rows % 2 == grid.Rows % 2;
}

WorldFoliageMask ComputeWorldFoliageMask(const WorldFoliageLayer& layer, math::Vector2 positionMesh)
{
    WorldFoliageMask mask{ .Coverage = layer.Coverage };
    for (const WorldFoliageStroke& stroke : layer.Strokes)
    {
        const float32 weight = ComputeTerrainStrokeWeight(stroke.Shape, positionMesh);
        if (weight == 0)
        {
            continue;
        }
        if (stroke.Kind == WorldFoliageStrokeKind::Clear)
        {
            mask.Clearing = math::Max(mask.Clearing, weight * stroke.Shape.Value);
            continue;
        }
        mask.Coverage = math::Lerp(mask.Coverage, stroke.Shape.Value, weight);
        if (stroke.ShouldReplant == true)
        {
            mask.Clearing *= 1 - weight;
        }
    }
    return mask;
}

QString GetWorldFoliageLayerName(const WorldFoliageLayer& layer)
{
    const WorldFoliageSpecies* speciesOrNull = FindWorldFoliageSpeciesOrNull(layer.SpeciesKey);
    return QStringLiteral("%1 (layer %2)")
        .arg(speciesOrNull != nullptr ? speciesOrNull->Name : QStringLiteral("Unknown plant"))
        .arg(layer.Id);
}
} // namespace ludus::editor
