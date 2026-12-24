#include "internal/world_terrain_waterways.h"

#include "internal/world_terrain.h"

#include <ludus/content/terrain/terrain_rivers.h>
#include <ludus/foundation/math/scalar.hpp>

#include <QJsonArray>
#include <QJsonValue>

namespace ludus::editor
{
namespace
{
namespace math = foundation::math;
namespace terrain = content::terrain;
using foundation::float32;
using foundation::float64;
using foundation::Move;
using foundation::uint32;
using foundation::uint8;
using foundation::usize;

constexpr QLatin1StringView OUTLETS_FIELD("outlets");
constexpr QLatin1StringView LAKES_FIELD("lakes");
constexpr QLatin1StringView CROSSINGS_FIELD("crossings");
constexpr QLatin1StringView BANK_FIELD("bankExclusion");
constexpr QLatin1StringView CUT_FIELD("maximumCut");
constexpr QLatin1StringView POSITION_FIELD("position");
constexpr QLatin1StringView LEVEL_FIELD("level");
constexpr QLatin1StringView FROM_FIELD("from");
constexpr QLatin1StringView TO_FIELD("to");
constexpr QLatin1StringView RADIUS_FIELD("radius");
constexpr qsizetype WATERWAY_FIELDS = 5;
constexpr qsizetype LAKE_FIELDS = 2;
constexpr qsizetype CROSSING_FIELDS = 3;
/// Water a repaired dry lake gets above its bed.
constexpr float32 REPAIRED_LAKE_DEPTH_METRES = 0.5F;
/// Decimals of heights in messages.
constexpr foundation::int32 HEIGHT_DECIMALS = 2;

[[nodiscard]] bool ReadNumber(const QJsonValue& value, float64 minimum, float64 maximum, float32& outNumber)
{
    if (value.isDouble() == false || (value.toDouble() >= minimum && value.toDouble() <= maximum) == false)
    {
        return false;
    }
    outNumber = static_cast<float32>(value.toDouble());
    return true;
}

[[nodiscard]] math::Vector2 GetHalfExtent(const QJsonObject& recipe)
{
    return {static_cast<float32>(recipe.value(QStringLiteral("width")).toDouble() * 0.5),
            static_cast<float32>(recipe.value(QStringLiteral("depth")).toDouble() * 0.5)};
}

[[nodiscard]] bool ReadPosition(const QJsonValue& value, math::Vector2 halfExtentMesh, math::Vector2& outPositionMesh)
{
    const QJsonArray pair = value.toArray();
    return pair.size() == 2 &&
           ReadNumber(pair[0],
                      static_cast<float64>(-halfExtentMesh.X),
                      static_cast<float64>(halfExtentMesh.X),
                      outPositionMesh.X) == true &&
           ReadNumber(pair[1],
                      static_cast<float64>(-halfExtentMesh.Y),
                      static_cast<float64>(halfExtentMesh.Y),
                      outPositionMesh.Y) == true;
}

[[nodiscard]] QJsonArray WritePosition(math::Vector2 positionMesh)
{
    return {static_cast<float64>(positionMesh.X), static_cast<float64>(positionMesh.Y)};
}

[[nodiscard]] bool ReadLake(const QJsonValue& value, math::Vector2 halfExtentMesh, terrain::TerrainLakeLevel& outLake)
{
    const QJsonObject lake = value.toObject();
    return lake.size() == LAKE_FIELDS &&
           ReadPosition(lake.value(POSITION_FIELD), halfExtentMesh, outLake.PositionMetres) == true &&
           ReadNumber(lake.value(LEVEL_FIELD),
                      -MAX_TERRAIN_WATER_LEVEL_METRES,
                      MAX_TERRAIN_WATER_LEVEL_METRES,
                      outLake.LevelMetres) == true;
}

[[nodiscard]] bool
ReadCrossing(const QJsonValue& value, math::Vector2 halfExtentMesh, terrain::TerrainCrossing& outCrossing)
{
    const QJsonObject crossing = value.toObject();
    return crossing.size() == CROSSING_FIELDS &&
           ReadPosition(crossing.value(FROM_FIELD), halfExtentMesh, outCrossing.FromMetres) == true &&
           ReadPosition(crossing.value(TO_FIELD), halfExtentMesh, outCrossing.ToMetres) == true &&
           ReadNumber(crossing.value(RADIUS_FIELD),
                      0,
                      MAX_TERRAIN_WATER_REACH_METRES,
                      outCrossing.LandingRadiusMetres) == true &&
           outCrossing.LandingRadiusMetres > 0;
}

[[nodiscard]] QString FormatHeight(float32 metres)
{
    return QString::number(static_cast<float64>(metres), 'f', HEIGHT_DECIMALS);
}

/// The problem and the next step for one conflict. Constraints are numbered from one, as the panel lists them.
[[nodiscard]] QString DescribeConflict(const terrain::TerrainWaterwayConflict& conflict)
{
    const uint32 number = conflict.Constraint + 1;
    const QString value = FormatHeight(conflict.ValueMetres);
    const QString limit = FormatHeight(conflict.LimitMetres);
    switch (conflict.Kind)
    {
        case terrain::TerrainWaterwayConflictKind::None:
            break;
        case terrain::TerrainWaterwayConflictKind::LakeHasNoBasin:
            return QStringLiteral("Lake %1 has no basin: the ground there drains freely. Move the lake into a hollow, "
                                  "or lower the terrain there first.")
                .arg(number);
        case terrain::TerrainWaterwayConflictKind::LakeIsDry:
            return QStringLiteral("Lake %1 is dry: its level is %2 m and the ground there is at %3 m. Raise the level "
                                  "above the ground.")
                .arg(number)
                .arg(value, limit);
        case terrain::TerrainWaterwayConflictKind::LakeAboveSpill:
            return QStringLiteral("Lake %1 spills: its level is %2 m and its basin holds water up to %3 m. Lower the "
                                  "level, or raise the terrain around the lake.")
                .arg(number)
                .arg(value, limit);
        case terrain::TerrainWaterwayConflictKind::LakeLevelsDisagree:
            return conflict.OtherConstraint == terrain::TERRAIN_WATERWAY_NONE
                       ? QStringLiteral("Lake %1 cannot stand at %2 m: the water below it stands at %3 m. Use one "
                                        "level.")
                             .arg(number)
                             .arg(value, limit)
                       : QStringLiteral("Lakes %1 and %2 share one basin at different levels, %3 m and %4 m. Keep one "
                                        "of them.")
                             .arg(number)
                             .arg(conflict.OtherConstraint + 1)
                             .arg(value, limit);
        case terrain::TerrainWaterwayConflictKind::CrossingOnOutlet:
            return QStringLiteral("Crossing %1 covers an outlet. Move the outlet or the crossing.").arg(number);
        case terrain::TerrainWaterwayConflictKind::CrossingBlocksRiver:
            return QStringLiteral("Crossing %1 closes the river's only way out. Move the crossing or reduce its "
                                  "landing radius.")
                .arg(number);
        case terrain::TerrainWaterwayConflictKind::CrossingFlooded:
            return QStringLiteral("Crossing %1 is under water: its ground is at %2 m and the water stands at %3 m. "
                                  "Move the crossing or lower the water.")
                .arg(number)
                .arg(value, limit);
        case terrain::TerrainWaterwayConflictKind::CrossingMissesRiver:
            return QStringLiteral("No river passes between the landings of crossing %1. Move the crossing to a river, "
                                  "or lower River sources so that one reaches it.")
                .arg(number);
        case terrain::TerrainWaterwayConflictKind::CutTooDeep:
            return conflict.Constraint == terrain::TERRAIN_WATERWAY_NONE
                       ? QStringLiteral("A river would cut %1 m into the ground, and the limit is %2 m. Raise the cut "
                                        "limit or River sources.")
                             .arg(value, limit)
                       : QStringLiteral("The river below lake %1 would cut %2 m into the ground, and the limit is "
                                        "%3 m. Raise the lake's level or the cut limit.")
                             .arg(number)
                             .arg(value, limit);
        case terrain::TerrainWaterwayConflictKind::Unsettled:
            return QStringLiteral("The rivers keep changing course on this terrain. Raise River sources for fewer "
                                  "rivers, or smooth the terrain around them.");
    }
    return QStringLiteral("The water could not be solved. Change the terrain source or turn off Carve rivers.");
}

/// Outline each outlet and landing and connect a crossing's landings, on the carved ground.
void AppendMarkers(const terrain::TerrainFieldGrid& grid,
                   const QList<math::Vector3>& positionsMesh,
                   const QList<uint32>& outlets,
                   const TerrainWaterwaySettings& settings,
                   TerrainWaterwayBuild& outBuild)
{
    const auto appendDiamond = [&](math::Vector3 centreMesh, float32 radiusMetres) -> void {
        outBuild.LinesMesh.append({{centreMesh.X - radiusMetres, centreMesh.Y, centreMesh.Z},
                                   {centreMesh.X, centreMesh.Y, centreMesh.Z - radiusMetres},
                                   {centreMesh.X + radiusMetres, centreMesh.Y, centreMesh.Z},
                                   {centreMesh.X, centreMesh.Y, centreMesh.Z + radiusMetres},
                                   {centreMesh.X - radiusMetres, centreMesh.Y, centreMesh.Z}});
    };
    const auto findGround = [&](math::Vector2 positionMesh) -> math::Vector3 {
        const math::Vector3 originMesh = positionsMesh.first();
        const float64 column = math::Clamp(static_cast<float64>((positionMesh.X - originMesh.X) / grid.SpacingXMetres),
                                           0.0,
                                           static_cast<float64>(grid.Columns - 1));
        const float64 row = math::Clamp(static_cast<float64>((positionMesh.Y - originMesh.Z) / grid.SpacingZMetres),
                                        0.0,
                                        static_cast<float64>(grid.Rows - 1));
        const qsizetype sample = (static_cast<qsizetype>(math::Floor(row + 0.5)) * grid.Columns) +
                                 static_cast<qsizetype>(math::Floor(column + 0.5));
        return {positionMesh.X, positionsMesh[sample].Y, positionMesh.Y};
    };
    for (const uint32 outlet : outlets)
    {
        appendDiamond(positionsMesh[static_cast<qsizetype>(outlet)],
                      math::Max(grid.SpacingXMetres, grid.SpacingZMetres));
    }
    for (const terrain::TerrainCrossing& crossing : settings.CrossingsMesh)
    {
        const math::Vector3 fromMesh = findGround(crossing.FromMetres);
        const math::Vector3 toMesh = findGround(crossing.ToMetres);
        outBuild.LinesMesh.append({fromMesh, toMesh});
        appendDiamond(fromMesh, crossing.LandingRadiusMetres);
        appendDiamond(toMesh, crossing.LandingRadiusMetres);
    }
}

void AppendLines(const terrain::TerrainFieldGrid& grid,
                 const QList<math::Vector3>& positionsMesh,
                 const terrain::TerrainWaterways& water,
                 TerrainWaterwayBuild& outBuild)
{
    const math::Vector3 originMesh = positionsMesh.first();
    for (const terrain::TerrainRiverSegment& segment : water.RiverSegments)
    {
        QList<math::Vector3> lineMesh;
        lineMesh.reserve(static_cast<qsizetype>(segment.PointCount));
        bool wasLake = false;
        for (uint32 point = segment.FirstPoint; point < segment.FirstPoint + segment.PointCount; ++point)
        {
            const uint32 sample = water.RiverPoints[point];
            const bool isLake = water.Water[sample] == terrain::TerrainWaterKind::Lake;
            if (wasLake == true && isLake == true)
            {
                // The shoreline shows the lake; the route that drainage takes across its flat surface does not matter.
                if (lineMesh.size() > 1)
                {
                    outBuild.LinesMesh.append(Move(lineMesh));
                }
                lineMesh.clear();
            }
            const math::Vector3 groundMesh = positionsMesh[static_cast<qsizetype>(sample)];
            lineMesh.append({groundMesh.X, water.RiverLevelsMetres[point], groundMesh.Z});
            wasLake = isLake;
        }
        if (lineMesh.size() > 1)
        {
            outBuild.LinesMesh.append(Move(lineMesh));
        }
    }
    for (const terrain::TerrainShoreLoop& loop : water.ShoreLoops)
    {
        const float32 levelMesh = water.Lakes[loop.Lake].LevelMetres;
        QList<math::Vector3> lineMesh;
        lineMesh.reserve(static_cast<qsizetype>(loop.PointCount) + 1);
        for (uint32 point = loop.FirstPoint; point < loop.FirstPoint + loop.PointCount; ++point)
        {
            const math::Vector2 positionMetres = water.ShorePointsMetres[point];
            lineMesh.append({originMesh.X + positionMetres.X, levelMesh, originMesh.Z + positionMetres.Y});
        }
        if (loop.IsClosed == true)
        {
            lineMesh.append(math::Vector3(lineMesh.first()));
        }
        outBuild.LinesMesh.append(Move(lineMesh));
    }
    outBuild.Exclusions =
        QList<uint8>(water.Exclusions.GetData(), water.Exclusions.GetData() + terrain::GetTerrainSampleCount(grid));
}

template <typename ElementType>
[[nodiscard]] foundation::BorrowedView<const ElementType> View(const QList<ElementType>& values)
{
    return {values.constData(), static_cast<usize>(values.size())};
}
} // namespace

bool ReadTerrainWaterways(const QJsonObject& recipe, TerrainWaterwaySettings& outSettings, QString& outError)
{
    TerrainWaterwaySettings settings;
    if (recipe.contains(TERRAIN_WATERWAYS_FIELD) == false)
    {
        outSettings = Move(settings);
        return true;
    }
    const QJsonObject saved = recipe.value(TERRAIN_WATERWAYS_FIELD).toObject();
    const math::Vector2 halfExtentMesh = GetHalfExtent(recipe);
    const QJsonArray outlets = saved.value(OUTLETS_FIELD).toArray();
    const QJsonArray lakes = saved.value(LAKES_FIELD).toArray();
    const QJsonArray crossings = saved.value(CROSSINGS_FIELD).toArray();
    if (saved.size() != WATERWAY_FIELDS || saved.value(OUTLETS_FIELD).isArray() == false ||
        saved.value(LAKES_FIELD).isArray() == false || saved.value(CROSSINGS_FIELD).isArray() == false ||
        ReadNumber(saved.value(BANK_FIELD), 0, MAX_TERRAIN_WATER_REACH_METRES, settings.BankMetres) == false ||
        ReadNumber(saved.value(CUT_FIELD), 0, MAX_TERRAIN_WATER_CUT_METRES, settings.MaximumCutMetres) == false ||
        settings.MaximumCutMetres <= 0)
    {
        outError = QStringLiteral("Set Bank clearance from 0 to %1 m and Cut limit above 0 to %2 m.")
                       .arg(MAX_TERRAIN_WATER_REACH_METRES)
                       .arg(MAX_TERRAIN_WATER_CUT_METRES);
        return false;
    }
    if (static_cast<usize>(outlets.size()) > terrain::MAX_TERRAIN_WATERWAY_OUTLETS ||
        static_cast<usize>(lakes.size()) > terrain::MAX_TERRAIN_WATERWAY_LAKES ||
        static_cast<usize>(crossings.size()) > terrain::MAX_TERRAIN_WATERWAY_CROSSINGS)
    {
        outError = QStringLiteral("Keep at most %1 outlets, %2 lakes and %3 crossings. Remove one to add another.")
                       .arg(terrain::MAX_TERRAIN_WATERWAY_OUTLETS)
                       .arg(terrain::MAX_TERRAIN_WATERWAY_LAKES)
                       .arg(terrain::MAX_TERRAIN_WATERWAY_CROSSINGS);
        return false;
    }
    for (const QJsonValue value : outlets)
    {
        math::Vector2 positionMesh;
        if (ReadPosition(value, halfExtentMesh, positionMesh) == false)
        {
            outError = QStringLiteral("Keep outlet %1 inside the terrain.").arg(settings.OutletsMesh.size() + 1);
            return false;
        }
        settings.OutletsMesh.append(positionMesh);
    }
    for (const QJsonValue value : lakes)
    {
        terrain::TerrainLakeLevel lake;
        if (ReadLake(value, halfExtentMesh, lake) == false)
        {
            outError = QStringLiteral("Keep lake %1 inside the terrain and its level from −%2 to %2 m.")
                           .arg(settings.LakesMesh.size() + 1)
                           .arg(MAX_TERRAIN_WATER_LEVEL_METRES);
            return false;
        }
        settings.LakesMesh.append(lake);
    }
    for (const QJsonValue value : crossings)
    {
        terrain::TerrainCrossing crossing;
        if (ReadCrossing(value, halfExtentMesh, crossing) == false)
        {
            outError = QStringLiteral("Keep both landings of crossing %1 inside the terrain and their radius above 0 "
                                      "to %2 m.")
                           .arg(settings.CrossingsMesh.size() + 1)
                           .arg(MAX_TERRAIN_WATER_REACH_METRES);
            return false;
        }
        settings.CrossingsMesh.append(crossing);
    }
    outSettings = Move(settings);
    return true;
}

void WriteTerrainWaterways(const TerrainWaterwaySettings& settings, QJsonObject& inoutRecipe)
{
    QJsonArray outlets;
    for (const math::Vector2 positionMesh : settings.OutletsMesh)
    {
        outlets.append(WritePosition(positionMesh));
    }
    QJsonArray lakes;
    for (const terrain::TerrainLakeLevel& lake : settings.LakesMesh)
    {
        lakes.append(QJsonObject{{POSITION_FIELD, WritePosition(lake.PositionMetres)},
                                 {LEVEL_FIELD, static_cast<float64>(lake.LevelMetres)}});
    }
    QJsonArray crossings;
    for (const terrain::TerrainCrossing& crossing : settings.CrossingsMesh)
    {
        crossings.append(QJsonObject{{FROM_FIELD, WritePosition(crossing.FromMetres)},
                                     {TO_FIELD, WritePosition(crossing.ToMetres)},
                                     {RADIUS_FIELD, static_cast<float64>(crossing.LandingRadiusMetres)}});
    }
    inoutRecipe.insert(TERRAIN_WATERWAYS_FIELD,
                       QJsonObject{{OUTLETS_FIELD, outlets},
                                   {LAKES_FIELD, lakes},
                                   {CROSSINGS_FIELD, crossings},
                                   {BANK_FIELD, static_cast<float64>(settings.BankMetres)},
                                   {CUT_FIELD, static_cast<float64>(settings.MaximumCutMetres)}});
    SetTerrainRecipeVersion(inoutRecipe);
}

qsizetype RemoveClippedTerrainWaterways(const QJsonObject& previous, QJsonObject& inoutRecipe)
{
    const math::Vector2 previousHalfExtentMesh = GetHalfExtent(previous);
    const math::Vector2 halfExtentMesh = GetHalfExtent(inoutRecipe);
    if (inoutRecipe.contains(TERRAIN_WATERWAYS_FIELD) == false ||
        (halfExtentMesh.X >= previousHalfExtentMesh.X && halfExtentMesh.Y >= previousHalfExtentMesh.Y))
    {
        return 0;
    }
    QJsonObject saved = inoutRecipe.value(TERRAIN_WATERWAYS_FIELD).toObject();
    qsizetype removed = 0;
    for (const QLatin1StringView field : {OUTLETS_FIELD, LAKES_FIELD, CROSSINGS_FIELD})
    {
        const QJsonArray entries = saved.value(field).toArray();
        QJsonArray retained;
        for (const QJsonValue value : entries)
        {
            const QJsonObject entry = value.toObject();
            math::Vector2 positionMesh;
            const bool isInside = field == OUTLETS_FIELD ? ReadPosition(value, halfExtentMesh, positionMesh)
                                  : field == LAKES_FIELD
                                      ? ReadPosition(entry.value(POSITION_FIELD), halfExtentMesh, positionMesh)
                                      : ReadPosition(entry.value(FROM_FIELD), halfExtentMesh, positionMesh) == true &&
                                            ReadPosition(entry.value(TO_FIELD), halfExtentMesh, positionMesh) == true;
            if (isInside == true)
            {
                retained.append(value);
            }
        }
        removed += entries.size() - retained.size();
        saved.insert(field, retained);
    }
    if (removed != 0)
    {
        inoutRecipe.insert(TERRAIN_WATERWAYS_FIELD, saved);
    }
    return removed;
}

bool SolveTerrainWaterways(const terrain::TerrainFieldGrid& grid,
                           float32 sourceShare,
                           const TerrainWaterwaySettings& settings,
                           QList<math::Vector3>& inoutPositionsMesh,
                           TerrainWaterLevels& outWater,
                           TerrainWaterwayBuild& outBuild,
                           terrain::TerrainWaterwayConflict& outConflict,
                           QString& outError)
{
    const usize samples = terrain::GetTerrainSampleCount(grid);
    LUDUS_REQUIRE(static_cast<usize>(inoutPositionsMesh.size()) == samples);
    // The solver measures from the first sample; authored positions are local to the terrain.
    const math::Vector2 originMesh{inoutPositionsMesh.first().X, inoutPositionsMesh.first().Z};
    const math::Vector2 extentMetres{static_cast<float32>(grid.Columns - 1) * grid.SpacingXMetres,
                                     static_cast<float32>(grid.Rows - 1) * grid.SpacingZMetres};
    const auto toGrid = [&](math::Vector2 positionMesh) -> math::Vector2 {
        return {math::Clamp(positionMesh.X - originMesh.X, 0.0F, extentMetres.X),
                math::Clamp(positionMesh.Y - originMesh.Y, 0.0F, extentMetres.Y)};
    };
    QList<float32> elevation;
    elevation.reserve(inoutPositionsMesh.size());
    for (const math::Vector3& positionMesh : inoutPositionsMesh)
    {
        elevation.append(positionMesh.Y);
    }
    QList<uint32> outlets;
    for (const math::Vector2 positionMesh : settings.OutletsMesh)
    {
        const uint32 sample = terrain::FindNearestTerrainBorderSample(grid, toGrid(positionMesh));
        if (outlets.contains(sample) == false)
        {
            outlets.append(sample);
        }
    }
    QList<terrain::TerrainLakeLevel> lakes = settings.LakesMesh;
    for (terrain::TerrainLakeLevel& lake : lakes)
    {
        lake.PositionMetres = toGrid(lake.PositionMetres);
    }
    QList<terrain::TerrainCrossing> crossings = settings.CrossingsMesh;
    for (terrain::TerrainCrossing& crossing : crossings)
    {
        crossing.FromMetres = toGrid(crossing.FromMetres);
        crossing.ToMetres = toGrid(crossing.ToMetres);
    }
    terrain::TerrainWaterwayParameters parameters;
    parameters.River = MakeTerrainRiverParameters(grid, sourceShare);
    parameters.BankExclusionMetres = settings.BankMetres;
    parameters.MaximumCutMetres = settings.MaximumCutMetres;
    parameters.MaximumPasses = terrain::MAX_TERRAIN_WATERWAY_PASSES;
    terrain::TerrainWaterwayConstraints constraints;
    constraints.OutletSamples = View(outlets);
    constraints.Lakes = View(lakes);
    constraints.Crossings = View(crossings);
    terrain::TerrainWaterways water;
    outConflict = {};
    if (terrain::TrySolveTerrainWaterways(grid, View(elevation), parameters, constraints, water, outConflict) !=
        terrain::TerrainWaterwayStatus::Success)
    {
        outError = DescribeConflict(outConflict);
        return false;
    }
    TerrainWaterLevels levels;
    levels.ShouldFollowGround = true;
    levels.LevelMesh = QList<float32>(water.WaterSurfaceMetres.GetData(), water.WaterSurfaceMetres.GetData() + samples);
    levels.IsWet.reserve(static_cast<qsizetype>(samples));
    for (usize sample = 0; sample < samples; ++sample)
    {
        levels.IsWet.append(water.Water[sample] != terrain::TerrainWaterKind::None ? 1 : 0);
        inoutPositionsMesh[static_cast<qsizetype>(sample)].Y = water.CarvedElevationMetres[sample];
    }
    TerrainWaterwayBuild build;
    AppendLines(grid, inoutPositionsMesh, water, build);
    AppendMarkers(grid, inoutPositionsMesh, outlets, settings, build);
    outWater = Move(levels);
    outBuild = Move(build);
    return true;
}

bool ProposeTerrainWaterRepair(const QJsonObject& recipe,
                               const terrain::TerrainWaterwayConflict& conflict,
                               TerrainWaterRepair& outRepair)
{
    TerrainWaterwaySettings settings;
    QString error;
    if (ReadTerrainWaterways(recipe, settings, error) == false)
    {
        return false;
    }
    const qsizetype index = static_cast<qsizetype>(conflict.Constraint);
    const qsizetype number = index + 1;
    TerrainWaterRepair repair;
    const auto setLakeLevel = [&](float32 levelMetres, const QString& verb) {
        repair.Action = QStringLiteral("%1 lake %2 to %3 m").arg(verb).arg(number).arg(FormatHeight(levelMetres));
        repair.Consequence = QStringLiteral("The level of lake %1 changes from %2 m to %3 m.")
                                 .arg(number)
                                 .arg(FormatHeight(settings.LakesMesh[index].LevelMetres), FormatHeight(levelMetres));
        settings.LakesMesh[index].LevelMetres = levelMetres;
    };
    const auto removeEntry = [&](const QString& kind) {
        repair.Action = QStringLiteral("Remove %1 %2").arg(kind).arg(number);
        repair.Consequence =
            QStringLiteral("%1 %2 is deleted from this terrain.")
                .arg(kind == QStringLiteral("lake") ? QStringLiteral("Lake") : QStringLiteral("Crossing"))
                .arg(number);
    };
    switch (conflict.Kind)
    {
        case terrain::TerrainWaterwayConflictKind::LakeAboveSpill:
            setLakeLevel(conflict.LimitMetres, QStringLiteral("Lower"));
            break;
        case terrain::TerrainWaterwayConflictKind::LakeIsDry:
            setLakeLevel(conflict.LimitMetres + REPAIRED_LAKE_DEPTH_METRES, QStringLiteral("Raise"));
            break;
        case terrain::TerrainWaterwayConflictKind::LakeLevelsDisagree:
            if (conflict.OtherConstraint == terrain::TERRAIN_WATERWAY_NONE)
            {
                setLakeLevel(conflict.LimitMetres, QStringLiteral("Set"));
                break;
            }
            [[fallthrough]];
        case terrain::TerrainWaterwayConflictKind::LakeHasNoBasin:
            removeEntry(QStringLiteral("lake"));
            settings.LakesMesh.removeAt(index);
            break;
        case terrain::TerrainWaterwayConflictKind::CrossingOnOutlet:
        case terrain::TerrainWaterwayConflictKind::CrossingBlocksRiver:
        case terrain::TerrainWaterwayConflictKind::CrossingFlooded:
        case terrain::TerrainWaterwayConflictKind::CrossingMissesRiver:
            removeEntry(QStringLiteral("crossing"));
            settings.CrossingsMesh.removeAt(index);
            break;
        case terrain::TerrainWaterwayConflictKind::CutTooDeep: {
            const float32 limitMetres = static_cast<float32>(math::Ceil(static_cast<float64>(conflict.ValueMetres)));
            if (static_cast<float64>(limitMetres) > MAX_TERRAIN_WATER_CUT_METRES)
            {
                return false;
            }
            repair.Action = QStringLiteral("Allow cuts to %1 m").arg(FormatHeight(limitMetres));
            repair.Consequence = QStringLiteral("The cut limit changes from %1 m to %2 m, so rivers may cut deeper "
                                                "channels.")
                                     .arg(FormatHeight(settings.MaximumCutMetres), FormatHeight(limitMetres));
            settings.MaximumCutMetres = limitMetres;
            break;
        }
        case terrain::TerrainWaterwayConflictKind::None:
        case terrain::TerrainWaterwayConflictKind::Unsettled:
            return false;
    }
    repair.Recipe = recipe;
    WriteTerrainWaterways(settings, repair.Recipe);
    outRepair = Move(repair);
    return true;
}
} // namespace ludus::editor
