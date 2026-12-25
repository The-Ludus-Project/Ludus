// Reads a World terrain entity as the EG0 height and exposure fields of climate generation.
#include "internal/world_climate_terrain.h"

#include "internal/render_scene.h"
#include "internal/world_document.h"
#include "internal/world_terrain.h"

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>

#include <QJsonArray>
#include <QJsonObject>
#include <QLatin1StringView>

namespace ludus::editor
{
namespace
{
using namespace Qt::StringLiterals;
namespace math = foundation::math;
namespace procedural = content::procedural;
using foundation::float32;
using foundation::float64;

constexpr float64 FULL_TURN_DEGREES = 360;
constexpr QLatin1StringView TRANSFORM_COMPONENT{"transform"};
constexpr QLatin1StringView COMPONENTS{"components"};

bool Fail(QString& outError, const QString& message)
{
    outError = message;
    return false;
}
} // namespace

QList<WorldClimateTerrain> ListClimateTerrains(const WorldDocument& world)
{
    QList<WorldClimateTerrain> terrains;
    if (world.HasBuiltInTerrain() == false)
    {
        return terrains;
    }
    for (const QJsonValue value : world.Draft().value("entities"_L1).toArray())
    {
        const QJsonObject entity = value.toObject();
        if (entity.value(COMPONENTS).toObject().contains(GetTerrainComponentId()) == true)
        {
            terrains.append({ .Key = world.GetEntityKey(entity), .Name = entity.value("name"_L1).toString() });
        }
    }
    return terrains;
}

bool TryReadTerrainPlacement(
    const WorldDocument& world,
    // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the key, then the alternative that errors offer.
    const QString& key,
    const QString& alternative,
    WorldTerrainPlacement& outPlacement,
    QString& outError)
{
    const QJsonObject entity = world.Entity(key);
    const QString name = entity.value("name"_L1).toString();
    const QJsonObject components = entity.value(COMPONENTS).toObject();
    if (components.contains(GetTerrainComponentId()) == false)
    {
        return Fail(outError,
                    QStringLiteral("The chosen terrain is no longer in the World. Choose another terrain, or %1.")
                        .arg(alternative));
    }
    const QJsonObject transform = components.value(TRANSFORM_COMPONENT).toObject();
    for (const QLatin1StringView axis : {"rx"_L1, "ry"_L1, "rz"_L1})
    {
        const float64 degrees = math::Abs(transform.value(axis).toDouble());
        if (degrees != 0 && degrees != FULL_TURN_DEGREES)
        {
            return Fail(outError,
                        QStringLiteral("Terrain “%1” is rotated, so it cannot be read on the World axes. Set its "
                                       "rotation to 0°, or %2.")
                            .arg(name, alternative));
        }
    }
    const math::Vector3d scale{
        transform.value("sx"_L1).toDouble(1),
        transform.value("sy"_L1).toDouble(1),
        transform.value("sz"_L1).toDouble(1),
    };
    if (scale.X <= 0 || scale.Y <= 0 || scale.Z <= 0)
    {
        return Fail(outError,
                    QStringLiteral("Terrain “%1” has a zero or negative scale. Give every axis a positive scale, or "
                                   "%2.")
                        .arg(name, alternative));
    }
    outPlacement =
    {
        .Name = name,
        .Recipe = components.value(GetTerrainComponentId()).toObject(),
        .OriginWorld = {transform.value("x"_L1).toDouble(),
                        transform.value("y"_L1).toDouble(),
                        transform.value("z"_L1).toDouble()},
        .Scale = scale,
    };
    return true;
}

bool TryBuildClimateTerrainFields(const WorldDocument& world,
                                  const QString& key,
                                  procedural::EnvironmentFieldSet& outFields,
                                  QString& outError)
{
    if (key.isEmpty() == true)
    {
        outFields = procedural::EnvironmentFieldSet{};
        return true;
    }
    WorldTerrainPlacement placement;
    if (TryReadTerrainPlacement(world, key, QStringLiteral("choose No terrain"), placement, outError) == false)
    {
        return false;
    }
    const QString& name = placement.Name;
    const math::Vector3d& scale = placement.Scale;
    PreviewMesh mesh;
    content::terrain::TerrainFieldGrid grid{};
    QString meshError;
    if (BuildTerrainMesh(placement.Recipe, mesh, grid, meshError) == false)
    {
        return Fail(outError, QStringLiteral("Terrain “%1” cannot be generated. %2").arg(name, meshError));
    }
    foundation::Array<float32> elevations;
    const float64 height = placement.OriginWorld.Y;
    for (const math::Vector3& positionMesh : mesh.Positions)
    {
        if (elevations.TryAdd(static_cast<float32>(height + (static_cast<float64>(positionMesh.Y) * scale.Y))) == false)
        {
            return Fail(outError,
                        QStringLiteral("Memory for the terrain fields could not be allocated. Close other "
                                       "documents and try again."));
        }
    }
    LUDUS_ASSERT(mesh.Positions.isEmpty() == false);
    procedural::EnvironmentTerrainSource source{};
    source.SourceRevision = 1;
    source.Grid = grid;
    source.Grid.SpacingXMetres = static_cast<float32>(static_cast<float64>(grid.SpacingXMetres) * scale.X);
    source.Grid.SpacingZMetres = static_cast<float32>(static_cast<float64>(grid.SpacingZMetres) * scale.Z);
    source.WorldOriginXMetres = placement.OriginWorld.X + (static_cast<float64>(mesh.Positions.first().X) * scale.X);
    source.WorldOriginZMetres = placement.OriginWorld.Z + (static_cast<float64>(mesh.Positions.first().Z) * scale.Z);
    source.ElevationMetres = elevations.AsView();
    source.ShouldComputeDrainage = false;
    const bool isNamed = source.SourceName.TryAssign("world.terrain") == foundation::StringStatus::Ok;
    LUDUS_ASSERT(isNamed == true);
    static_cast<void>(isNamed);
    procedural::EnvironmentFieldSet fields;
    if (procedural::TryBuildEnvironmentFieldSet({ .TerrainOrNull = &source }, fields) !=
        procedural::EnvironmentFieldStatus::Success)
    {
        return Fail(outError,
                    QStringLiteral("The height and exposure of terrain “%1” cannot be read. Check its size and scale, "
                                   "or choose No terrain.")
                        .arg(name));
    }
    outFields = foundation::Move(fields);
    return true;
}
} // namespace ludus::editor
