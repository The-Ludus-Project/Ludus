#include "internal/world_ambience_generation.h"

#include "internal/biome_sources.h"
#include "internal/world_climate.h"
#include "internal/world_climate_terrain.h"
#include "internal/world_document.h"
#include "internal/world_terrain.h"

#include <ludus/content/procedural/ambience/ambience_generation.h>
#include <ludus/content/procedural/biome/biome_classification.h>
#include <ludus/content/procedural/biome/biome_source.h>
#include <ludus/content/procedural/environment/environment_fields.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/math/scalar.hpp>

#include <QDir>
#include <QFile>
#include <QJsonValue>

namespace ludus::editor
{
namespace
{
using namespace Qt::StringLiterals;
using namespace foundation;
namespace ambience = content::ambience;
namespace procedural = content::procedural;
using procedural::EnvironmentFieldChannel;

const QString OUT_OF_MEMORY =
    QStringLiteral("Not enough memory to generate ambience zones. Close other documents and try again.");

[[nodiscard]] QString ToQString(std::string_view text)
{
    return QString::fromUtf8(text.data(), static_cast<qsizetype>(text.size()));
}

bool Fail(QString& outError, const QString& message)
{
    outError = message;
    return false;
}

/// Terrain samples in World space, and which of them are under water.
struct TerrainSamples final
{
    procedural::AmbienceTerrainLattice Lattice;
    Array<float32> ElevationMetres;
    Array<uint8> IsWet;
    bool HasWater = false;
};

/// Mark the samples whose generated water surface is above the ground.
void MarkWater(const TerrainBuild& build, TerrainSamples& inoutSamples)
{
    const math::Vector3 firstMesh = build.Mesh.Positions.first();
    for (const math::Vector3& waterMesh : build.Water.Positions)
    {
        // Every vertex of the water mesh stands over a terrain sample.
        const float64 column = math::Floor(
            (static_cast<float64>(waterMesh.X - firstMesh.X) / static_cast<float64>(build.Grid.SpacingXMetres)) + 0.5);
        const float64 row = math::Floor(
            (static_cast<float64>(waterMesh.Z - firstMesh.Z) / static_cast<float64>(build.Grid.SpacingZMetres)) + 0.5);
        if (column < 0 || row < 0 || column >= build.Grid.Columns || row >= build.Grid.Rows)
        {
            continue;
        }
        const usize index = (static_cast<usize>(row) * build.Grid.Columns) + static_cast<usize>(column);
        if (waterMesh.Y > build.Mesh.Positions[static_cast<qsizetype>(index)].Y)
        {
            inoutSamples.IsWet[index] = 1;
            inoutSamples.HasWater = true;
        }
    }
}

bool TryReadTerrain(const WorldDocument& world, const QString& key, TerrainSamples& outSamples, QString& outError)
{
    if (key.isEmpty() == true)
    {
        return Fail(outError, QStringLiteral("Choose a terrain. Add one in the World first if the list is empty."));
    }
    WorldTerrainPlacement placement;
    if (TryReadTerrainPlacement(world, key, QStringLiteral("choose another terrain"), placement, outError) == false)
    {
        return false;
    }
    TerrainBuild build;
    QString buildError;
    if (BuildTerrain(placement.Recipe, build, buildError) == false)
    {
        return Fail(outError, QStringLiteral("Terrain “%1” cannot be generated. %2").arg(placement.Name, buildError));
    }
    const math::Vector3 firstMesh = build.Mesh.Positions.first();
    outSamples.Lattice =
    {
        .OriginXWorld = placement.OriginWorld.X + (static_cast<float64>(firstMesh.X) * placement.Scale.X),
        .OriginZWorld = placement.OriginWorld.Z + (static_cast<float64>(firstMesh.Z) * placement.Scale.Z),
        .SpacingXMetres = static_cast<float64>(build.Grid.SpacingXMetres) * placement.Scale.X,
        .SpacingZMetres = static_cast<float64>(build.Grid.SpacingZMetres) * placement.Scale.Z,
        .Columns = build.Grid.Columns,
        .Rows = build.Grid.Rows,
    };
    if (outSamples.IsWet.TryResize(static_cast<usize>(build.Mesh.Positions.size()), 0) == false)
    {
        return Fail(outError, OUT_OF_MEMORY);
    }
    for (const math::Vector3& positionMesh : build.Mesh.Positions)
    {
        const float64 elevation = placement.OriginWorld.Y + (static_cast<float64>(positionMesh.Y) * placement.Scale.Y);
        if (outSamples.ElevationMetres.TryAdd(static_cast<float32>(elevation)) == false)
        {
            return Fail(outError, OUT_OF_MEMORY);
        }
    }
    MarkWater(build, outSamples);
    return true;
}

bool TryReadSource(const QString& path, QByteArray& outBytes)
{
    QFile file(path);
    if (file.open(QIODevice::ReadOnly) == false ||
        file.size() > static_cast<qint64>(procedural::MAX_BIOME_SOURCE_BYTES))
    {
        return false;
    }
    outBytes = file.readAll();
    return true;
}

[[nodiscard]] std::string_view ToView(const QByteArray& bytes)
{
    return {bytes.constData(), static_cast<usize>(bytes.size())};
}

/// The recipe's classifier over every definition of the project.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the project, then a path inside it.
bool TryLoadClassifier(const QString& projectRoot,
                       const QString& recipePath,
                       Array<procedural::BiomeDefinition>& outDefinitions,
                       procedural::BiomeClassifier& outClassifier,
                       QString& outError)
{
    const QDir root(projectRoot);
    QByteArray bytes;
    procedural::BiomeSourceReport report;
    procedural::BiomeClassificationRecipe recipe;
    if (TryReadSource(root.filePath(recipePath), bytes) == false)
    {
        return Fail(outError,
                    QStringLiteral("Biome recipe %1 cannot be read. Restore the file or choose another recipe.")
                        .arg(recipePath));
    }
    if (procedural::TryReadBiomeRecipeSource(ToView(bytes), recipe, report) != procedural::BiomeStatus::Success)
    {
        return Fail(outError,
                    QStringLiteral("Biome recipe %1: %2 Correct %3 in the file.")
                        .arg(recipePath,
                             ToQString(report.Failure.Message.View()),
                             ToQString(report.Failure.Property.GetView())));
    }
    const QStringList paths = ListBiomeSources(projectRoot, {ToQString(procedural::BIOME_DEFINITION_SUFFIX)});
    for (const QString& path : paths)
    {
        procedural::BiomeDefinition definition;
        if (TryReadSource(path, bytes) == false ||
            procedural::TryReadBiomeDefinitionSource(ToView(bytes), definition, report) !=
                procedural::BiomeStatus::Success)
        {
            return Fail(outError,
                        QStringLiteral("Biome definition %1 cannot be read. Check it in Tools > Biome Definitions.")
                            .arg(root.relativeFilePath(path)));
        }
        if (outDefinitions.TryAdd(Move(definition)) == false)
        {
            return Fail(outError, OUT_OF_MEMORY);
        }
    }
    procedural::BiomeDiagnostics diagnostics;
    if (procedural::TryCreateBiomeClassifier(outDefinitions.AsView(), recipe, outClassifier, diagnostics) ==
        procedural::BiomeStatus::Success)
    {
        return true;
    }
    if (diagnostics.Items.IsEmpty() == true)
    {
        return Fail(outError, OUT_OF_MEMORY);
    }
    const procedural::BiomeDiagnostic& first = diagnostics.Items[0];
    const bool isDefinition =
        first.Target != procedural::BiomePropertyKind::Recipe && first.Element < static_cast<usize>(paths.size());
    return Fail(outError,
                QStringLiteral("%1, %2: %3 Correct it in Tools > Biome Definitions or in the recipe file.")
                    .arg(isDefinition == true ? root.relativeFilePath(paths[static_cast<qsizetype>(first.Element)])
                                              : recipePath,
                         ToQString(first.Property.GetView()),
                         ToQString(first.Message.View())));
}

bool TryClassify(const WorldDocument& world,
                 const TerrainSamples& samples,
                 const procedural::BiomeClassifier& classifier,
                 procedural::BiomeClassification& outClassification,
                 QString& outError)
{
    procedural::EnvironmentTerrainSource source{};
    source.SourceRevision = 1;
    source.Grid =
    {
        .Columns = samples.Lattice.Columns,
        .Rows = samples.Lattice.Rows,
        .SpacingXMetres = static_cast<float32>(samples.Lattice.SpacingXMetres),
        .SpacingZMetres = static_cast<float32>(samples.Lattice.SpacingZMetres),
    };
    source.WorldOriginXMetres = samples.Lattice.OriginXWorld;
    source.WorldOriginZMetres = samples.Lattice.OriginZWorld;
    source.ElevationMetres = samples.ElevationMetres.AsView();
    source.ShouldComputeDrainage = classifier.IsChannelUsed(EnvironmentFieldChannel::DrainageFlowDirection) == true ||
                                   classifier.IsChannelUsed(EnvironmentFieldChannel::DrainageAccumulation) == true ||
                                   classifier.IsChannelUsed(EnvironmentFieldChannel::Wetness) == true;
    const QJsonValue climate = world.Draft().value(WORLD_CLIMATE);
    procedural::EnvironmentClimateNormals normals;
    if (climate.isUndefined() == false)
    {
        Array<uint8> cooked;
        if (TryCookWorldClimate(climate, cooked, outError) == false)
        {
            return false;
        }
        if (procedural::TryBuildEnvironmentClimateNormalsFromBlob(cooked.AsView(), 0, {}, normals) !=
            procedural::EnvironmentFieldStatus::Success)
        {
            return Fail(outError,
                        QStringLiteral("The World climate cannot supply biome inputs. Check it in Environment and "
                                       "generate the zones again."));
        }
    }
    procedural::EnvironmentFieldSet fields;
    const procedural::EnvironmentFieldBuildInput input
    {
        .TerrainOrNull = &source,
        .ClimateNormalsOrNull = climate.isUndefined() == true ? nullptr : &normals,
    };
    if (procedural::TryBuildEnvironmentFieldSet(input, fields) != procedural::EnvironmentFieldStatus::Success)
    {
        return Fail(outError,
                    QStringLiteral("The terrain cannot supply biome inputs. Check its size and scale, or generate "
                                   "from water alone."));
    }
    procedural::BiomeClassificationFailure failure;
    const content::terrain::TerrainSampleRegion region
    {
        .Maximum =
        {
            .X = static_cast<int64>(samples.Lattice.Columns) - 1,
            .Z = static_cast<int64>(samples.Lattice.Rows) - 1,
        },
    };
    if (classifier.TryClassify(fields, region, outClassification, failure) !=
        procedural::BiomeClassificationStatus::Success)
    {
        return Fail(outError,
                    QStringLiteral("%1 %2").arg(ToQString(failure.Message.View()), ToQString(failure.Repair.View())));
    }
    return true;
}

[[nodiscard]] QString GetZoneName(const ambience::AmbienceZones& zones, const ambience::AmbienceZoneId& zoneId)
{
    for (const ambience::AmbienceZone& zone : zones.Zones)
    {
        if (zone.Id.GetView() == zoneId.GetView())
        {
            return ToQString(zone.Name.GetView());
        }
    }
    return ToQString(zoneId.GetView());
}
} // namespace

QStringList ListWorldBiomeRecipes(const QString& projectRoot)
{
    QStringList recipes;
    const QDir root(projectRoot);
    for (const QString& path : ListBiomeSources(projectRoot, {ToQString(procedural::BIOME_RECIPE_SUFFIX)}))
    {
        recipes.append(root.relativeFilePath(path));
    }
    return recipes;
}

bool TryGenerateWorldAmbienceZones(const WorldDocument& world,
                                   const QString& projectRoot,
                                   const WorldAmbienceRequest& request,
                                   const ambience::AmbienceZones& previous,
                                   ambience::AmbienceZones& outZones,
                                   QStringList& outSummary,
                                   QString& outError)
{
    TerrainSamples samples;
    if (TryReadTerrain(world, request.Terrain, samples, outError) == false)
    {
        return false;
    }
    const bool hasRecipe = request.Recipe.isEmpty() == false;
    if (hasRecipe == false && (request.ShouldIncludeWater == false || samples.HasWater == false))
    {
        return Fail(outError,
                    request.ShouldIncludeWater == true
                        ? QStringLiteral("This terrain has no water. Choose a biome recipe, or turn on Carve rivers in "
                                         "the terrain.")
                        : QStringLiteral("Choose a biome recipe or turn on Water."));
    }
    Array<procedural::BiomeDefinition> definitions;
    procedural::BiomeClassifier classifier;
    procedural::BiomeClassification classification;
    if (hasRecipe == true &&
        (TryLoadClassifier(projectRoot, request.Recipe, definitions, classifier, outError) == false ||
         TryClassify(world, samples, classifier, classification, outError) == false))
    {
        return false;
    }
    ambience::AmbienceGeneration settings;
    settings.IsPresent = true;
    settings.ShouldIncludeWater = request.ShouldIncludeWater;
    settings.WaterReachMetres = request.WaterReachMetres;
    const QByteArray terrain = request.Terrain.toUtf8();
    const QByteArray recipe = request.Recipe.toUtf8();
    if (settings.Terrain.TryAssign(ToView(terrain)) != StringStatus::Ok ||
        settings.Recipe.TryAssign(ToView(recipe)) != StringStatus::Ok)
    {
        return Fail(outError,
                    QStringLiteral("The recipe path is too long. Move the recipe to a folder with a shorter path."));
    }
    if (request.ShouldRestoreRemoved == false &&
        settings.Removed.TryAddRange(previous.Generation.Removed.AsView()) == false)
    {
        return Fail(outError, OUT_OF_MEMORY);
    }
    procedural::AmbienceGenerationInputs inputs;
    inputs.Lattice = samples.Lattice;
    inputs.ClassificationOrNull = hasRecipe == true ? &classification : nullptr;
    inputs.Definitions = definitions.AsView();
    inputs.WetSamples = samples.HasWater == true ? samples.IsWet.AsView() : BorrowedView<const uint8>{};
    inputs.SettingsOrNull = &settings;
    procedural::AmbienceGenerationReport report;
    ambience::AmbienceZones zones;
    if (procedural::TryGenerateAmbienceZones(inputs, previous, zones, report) !=
        procedural::AmbienceGenerationStatus::Success)
    {
        return Fail(outError,
                    QStringLiteral("%1 %2").arg(ToQString(report.Message.View()), ToQString(report.Repair.View())));
    }
    outSummary.clear();
    for (const procedural::AmbienceGenerationEntry& entry : report.Entries)
    {
        const QString name = GetZoneName(zones, entry.Zone);
        outSummary.append(QStringLiteral("%1: %2, %3 m²")
                              .arg(name, ToQString(procedural::GetAmbienceActionName(entry.Action)))
                              .arg(entry.CoveredSquareMetres, 0, 'f', 0));
    }
    outZones = Move(zones);
    return true;
}
} // namespace ludus::editor
