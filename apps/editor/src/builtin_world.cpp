#include "internal/builtin_world.h"
#include "internal/render_scene.h"
#include "internal/render_scene_limits.h"
#include "internal/world_absorbing_medium.h"
#include "internal/world_aperture.h"
#include "internal/world_document.h"
#include "internal/world_probe_volume.h"
#include "internal/world_terrain.h"

#include "internal/material_inspection.h"
#include "internal/world_celestial_light.h"

#include <ludus/content/scene_format/luscn.h>
#include <ludus/foundation/math/quaternion.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/transform.hpp>
#include <ludus/graphics/renderer/lighting.hpp>

#include <QFile>
#include <QJsonArray>
#include <QJsonObject>
#include <QJsonValue>
#include <QSet>

namespace ludus::editor
{
namespace math = foundation::math;
namespace camera = gameplay::camera;
bool IsBuiltInWorld(const WorldDocument& world)
{
    return world.Schema().value(QStringLiteral("id")) == QJsonValue(QStringLiteral("ludus.world.default.v1"));
}
bool ReadBuiltInWorldAsset(const QString& name, QByteArray& outBytes, QString& outError)
{
    QFile file(QStringLiteral(":/world/") + name);
    if (name.contains(QLatin1Char('/')) == true || file.open(QIODevice::ReadOnly) == false || file.size() <= 0 ||
        file.size() > static_cast<foundation::int64>(MAX_PREVIEW_DOCUMENT_BYTES))
    {
        outError = QStringLiteral("Bundled World asset is unavailable: %1").arg(name);
        return false;
    }
    const QByteArray bytes = file.readAll();
    if (file.error() != QFileDevice::NoError || bytes.size() != file.size())
    {
        outError = QStringLiteral("Could not read bundled World asset: %1").arg(name);
        return false;
    }
    outBytes = bytes;
    return true;
}
namespace
{
constexpr foundation::float64 DEFAULT_PLAYER_EYE_HEIGHT_METRES = 1.65;
constexpr foundation::float32 FIRST_PERSON_MAXIMUM_PITCH_DEGREES = 89.9F;
constexpr foundation::float32 FIRST_PERSON_NEAR_METRES = 0.01F;
/// The schema defaults of one component's properties.
QJsonObject MakeDefaultValues(const WorldDocument& world, const QString& component)
{
    QJsonObject values;
    for (const QJsonValue property : world.Component(component).value(QStringLiteral("properties")).toArray())
    {
        const QJsonObject definition = property.toObject();
        values.insert(definition.value(QStringLiteral("id")).toString(), definition.value(QStringLiteral("default")));
    }
    return values;
}
QJsonObject MakeFirstPersonTransform(const WorldDocument& world)
{
    const QString transformKey = QStringLiteral("transform");
    QJsonObject transform = MakeDefaultValues(world, transformKey);
    transform.insert(QStringLiteral("y"), DEFAULT_PLAYER_EYE_HEIGHT_METRES);
    const QJsonObject scene = world.Draft().value(QStringLiteral("scene")).toObject();
    PreviewStartView start;
    if (TryParseStartView(scene.value(QStringLiteral("camera")).toObject(), start) == false)
    {
        return transform;
    }
    const QJsonObject position{{QStringLiteral("x"), start.EyeWorld.X},
                               {QStringLiteral("y"), start.EyeWorld.Y},
                               {QStringLiteral("z"), start.EyeWorld.Z}};
    // Imported camera coordinates can exceed the built-in entity Transform's bounds.
    for (const QJsonValue value : world.Component(transformKey).value(QStringLiteral("properties")).toArray())
    {
        const QJsonObject property = value.toObject();
        const QJsonValue coordinate = position.value(property.value(QStringLiteral("id")).toString());
        if (coordinate.isDouble() == true &&
            (coordinate.toDouble() < property.value(QStringLiteral("min")).toDouble() ||
             coordinate.toDouble() > property.value(QStringLiteral("max")).toDouble()))
        {
            return transform;
        }
    }
    const math::Vector3d directionWorld = start.TargetWorld - start.EyeWorld;
    const foundation::float64 horizontal =
        math::Sqrt(directionWorld.X * directionWorld.X + directionWorld.Z * directionWorld.Z);
    transform.insert(QStringLiteral("x"), start.EyeWorld.X);
    transform.insert(QStringLiteral("y"), start.EyeWorld.Y);
    transform.insert(QStringLiteral("z"), start.EyeWorld.Z);
    transform.insert(QStringLiteral("rx"), math::RadiansToDegrees(math::Atan2(directionWorld.Y, horizontal)));
    transform.insert(QStringLiteral("ry"),
                     horizontal > 0 ? math::RadiansToDegrees(math::Atan2(-directionWorld.X, -directionWorld.Z)) : 0);
    return transform;
}
} // namespace
bool HasWorldFirstPersonPlayer(const WorldDocument& world, const QString& id)
{
    return IsBuiltInWorld(world) == true && world.Entity(id)
                                                .value(QStringLiteral("components"))
                                                .toObject()
                                                .contains(QStringLiteral("firstPersonPlayer"));
}
QString GetStaticColliderComponentId()
{
    return QStringLiteral("staticCollider");
}
bool CanAttachWorldStaticCollider(const QJsonObject& entity)
{
    const QJsonObject components = entity.value(QStringLiteral("components")).toObject();
    return components.contains(GetStaticColliderComponentId()) == false &&
           (components.contains(QStringLiteral("renderable")) == true ||
            components.contains(GetTerrainComponentId()) == true ||
            components.contains(GetApertureComponentId()) == true ||
            entity.value(QStringLiteral("scene")).isObject() == true);
}
QSet<QString> GetWorldStaticColliderEntityIds(const WorldDocument& world)
{
    QSet<QString> ids;
    if (world.HasBuiltInSchema() == false)
    {
        return ids;
    }
    const QString component = GetStaticColliderComponentId();
    for (const QJsonValue value : world.Draft().value(QStringLiteral("entities")).toArray())
    {
        const QJsonObject entity = value.toObject();
        if (entity.value(QStringLiteral("components")).toObject().contains(component) == true)
        {
            ids.insert(world.GetEntityKey(entity));
        }
    }
    return ids;
}
bool ReadWorldFirstPersonPlayer(const WorldDocument& world,
                                const QString& id,
                                camera::CameraSample& outCamera,
                                foundation::float32& outSpeed,
                                QString& outError)
{
    if (HasWorldFirstPersonPlayer(world, id) == false)
    {
        outError = QStringLiteral("Select a First Person Player in the World hierarchy.");
        return false;
    }
    const QJsonObject components = world.Entity(id).value(QStringLiteral("components")).toObject();
    const QJsonObject transform = components.value(QStringLiteral("transform")).toObject();
    if (transform.isEmpty() == true)
    {
        outError = QStringLiteral("Add a Transform to the selected First Person Player to set its spawn position.");
        return false;
    }
    const foundation::float32 pitchDegrees =
        static_cast<foundation::float32>(transform.value(QStringLiteral("rx")).toDouble());
    const foundation::float32 yawDegrees =
        static_cast<foundation::float32>(transform.value(QStringLiteral("ry")).toDouble());
    math::Quaternion pitch;
    math::Quaternion yaw;
    if (math::TryFromAxisAngle(
            {1, 0, 0},
            math::DegreesToRadians(
                math::Clamp(pitchDegrees, -FIRST_PERSON_MAXIMUM_PITCH_DEGREES, FIRST_PERSON_MAXIMUM_PITCH_DEGREES)),
            pitch) != math::MathStatus::Success ||
        math::TryFromAxisAngle({0, 1, 0}, math::DegreesToRadians(yawDegrees), yaw) != math::MathStatus::Success)
    {
        outError = QStringLiteral("Set valid X and Y rotations on the selected First Person Player.");
        return false;
    }
    camera::CameraSample spawn;
    spawn.Pose.Position = {transform.value(QStringLiteral("x")).toDouble(),
                           transform.value(QStringLiteral("y")).toDouble(),
                           transform.value(QStringLiteral("z")).toDouble()};
    spawn.Pose.Orientation = yaw * pitch;
    spawn.Lens.Projection = camera::CameraProjection::PerspectiveInfinite;
    spawn.Lens.NearPlane = FIRST_PERSON_NEAR_METRES;
    outCamera = spawn;
    const QJsonObject player = components.value(QStringLiteral("firstPersonPlayer")).toObject();
    outSpeed = static_cast<foundation::float32>(player.value(QStringLiteral("speed")).toDouble());
    outError.clear();
    return true;
}
bool CreateWorldLuminaire(WorldDocument& inoutWorld,
                          const foundation::identity::EntropySource& entropy,
                          const WorldLuminairePlacement& placement,
                          QString& outId,
                          QString& outError)
{
    if (IsBuiltInWorld(inoutWorld) == false)
    {
        outError = QStringLiteral("Luminaire presets require the default World schema.");
        return false;
    }
    QJsonObject transform = MakeDefaultValues(inoutWorld, QStringLiteral("transform"));
    transform.insert(QStringLiteral("x"), static_cast<foundation::float64>(placement.PositionWorld.X));
    transform.insert(QStringLiteral("y"), static_cast<foundation::float64>(placement.PositionWorld.Y));
    transform.insert(QStringLiteral("z"), static_cast<foundation::float64>(placement.PositionWorld.Z));
    transform.insert(QStringLiteral("rx"), static_cast<foundation::float64>(placement.RotationDegrees.X));
    transform.insert(QStringLiteral("ry"), static_cast<foundation::float64>(placement.RotationDegrees.Y));
    transform.insert(QStringLiteral("rz"), static_cast<foundation::float64>(placement.RotationDegrees.Z));
    QJsonObject luminaire = MakeDefaultValues(inoutWorld, QStringLiteral("luminaire"));
    luminaire.insert(QStringLiteral("halfExtent"), static_cast<foundation::float64>(placement.HalfExtentWorld));
    return inoutWorld.CreateEntity(
        entropy,
        outError,
        QStringLiteral("Luminaire"),
        outId,
        QJsonObject{{QStringLiteral("transform"), transform}, {QStringLiteral("luminaire"), luminaire}},
        "Add Luminaire");
}
bool CreateWorldSun(WorldDocument& inoutWorld,
                    const foundation::identity::EntropySource& entropy,
                    const WorldSunPlacement& placement,
                    QString& outId,
                    QString& outError)
{
    if (IsBuiltInWorld(inoutWorld) == false)
    {
        outError = QStringLiteral("Light presets require the default World schema.");
        return false;
    }
    QJsonObject transform = MakeDefaultValues(inoutWorld, QStringLiteral("transform"));
    transform.insert(QStringLiteral("x"), static_cast<foundation::float64>(placement.PositionWorld.X));
    transform.insert(QStringLiteral("y"), static_cast<foundation::float64>(placement.PositionWorld.Y));
    transform.insert(QStringLiteral("z"), static_cast<foundation::float64>(placement.PositionWorld.Z));
    transform.insert(QStringLiteral("rx"), static_cast<foundation::float64>(placement.RotationDegrees.X));
    transform.insert(QStringLiteral("ry"), static_cast<foundation::float64>(placement.RotationDegrees.Y));
    transform.insert(QStringLiteral("rz"), static_cast<foundation::float64>(placement.RotationDegrees.Z));
    QJsonObject light = MakeDefaultValues(inoutWorld, QStringLiteral("light"));
    light.insert(QStringLiteral("kind"), QStringLiteral("directional"));
    if (inoutWorld.HasBuiltInSchema() == true)
    {
        light.insert(WORLD_CELESTIAL_ROLE, WORLD_CELESTIAL_STATIC_SUN);
    }
    light.insert(QStringLiteral("intensity"), static_cast<foundation::float64>(placement.IlluminanceLux));
    return inoutWorld.CreateEntity(
        entropy,
        outError,
        QStringLiteral("Sun"),
        outId,
        QJsonObject{{QStringLiteral("transform"), transform}, {QStringLiteral("light"), light}},
        "Add Sun");
}
bool CreateWorldSubstituteLight(WorldDocument& inoutWorld,
                                const foundation::identity::EntropySource& entropy,
                                const RenderScene& presented,
                                const QString& meshId,
                                bool isSpot,
                                QString& outId,
                                QString& outError)
{
    using namespace foundation;
    const QJsonObject entity = inoutWorld.Entity(meshId);
    QJsonObject placement = entity.value(QStringLiteral("scene")).toObject();
    const PreviewObject* objectOrNull = nullptr;
    for (const PreviewObject& object : presented.Objects)
    {
        if (object.Id == meshId)
        {
            objectOrNull = &object;
            break;
        }
    }
    if (inoutWorld.HasBuiltInSchema() == false || placement.isEmpty() == true || objectOrNull == nullptr ||
        objectOrNull->Surface < 0 || objectOrNull->Surface >= presented.Surfaces.size())
    {
        outError = QStringLiteral("Select a loaded emissive mesh in a default World.");
        return false;
    }
    const PreviewObject& object = *objectOrNull;
    const PreviewSurface& surface = presented.Surfaces[object.Surface];
    const resources::SceneMaterial* materialOrNull = GetSceneObjectMaterialOrNull(presented, meshId);
    if (materialOrNull == nullptr || materialOrNull->Emission == math::Vector3{} ||
        surface.HasUnresolvedMaterial == true)
    {
        outError = QStringLiteral("Choose a mesh with a resolved emissive material.");
        return false;
    }
    const BorrowedView<const math::Vector3> positions = GetRenderSceneMeshPositions(presented, object.Mesh);
    const BorrowedView<const uint32> indices = GetRenderSceneMeshIndices(presented, object.Mesh);
    constexpr usize TRIANGLE_CORNERS = 3;
    float64 areaWorld = 0;
    float64 largestAreaWorld = 0;
    math::Vector3 directionMesh{0, 0, -1};
    math::Vector3 positionMesh{};
    math::Vector3d weightedPositionMesh{};
    for (usize index = 0; index + TRIANGLE_CORNERS <= indices.GetSize(); index += TRIANGLE_CORNERS)
    {
        const math::Vector3 originMesh = positions[indices[index]];
        const math::Vector3 firstEdgeMesh = positions[indices[index + 1]] - originMesh;
        const math::Vector3 secondEdgeMesh = positions[indices[index + 2]] - originMesh;
        const math::Vector3 firstEdgeWorld = math::TransformVector(object.Transform, firstEdgeMesh);
        const math::Vector3 secondEdgeWorld = math::TransformVector(object.Transform, secondEdgeMesh);
        const float64 triangleAreaWorld =
            0.5 * static_cast<float64>(math::Length(math::Cross(firstEdgeWorld, secondEdgeWorld)));
        const math::Vector3 centerMesh =
            originMesh + (firstEdgeMesh + secondEdgeMesh) / static_cast<float32>(TRIANGLE_CORNERS);
        areaWorld += triangleAreaWorld;
        weightedPositionMesh = weightedPositionMesh + math::Vector3d{static_cast<float64>(centerMesh.X),
                                                                     static_cast<float64>(centerMesh.Y),
                                                                     static_cast<float64>(centerMesh.Z)} *
                                                          triangleAreaWorld;
        if (triangleAreaWorld > largestAreaWorld &&
            math::TryNormalize(math::Cross(firstEdgeMesh, secondEdgeMesh), directionMesh) == math::MathStatus::Success)
        {
            largestAreaWorld = triangleAreaWorld;
            positionMesh = centerMesh;
        }
    }
    if (areaWorld <= 0 || math::IsFinite(areaWorld) == false)
    {
        outError = QStringLiteral("Give the fixture mesh a nonzero surface area before adding its substitute light.");
        return false;
    }

    if (isSpot == false)
    {
        const math::Vector3d centerMesh = weightedPositionMesh * (1 / areaWorld);
        positionMesh = {static_cast<float32>(centerMesh.X),
                        static_cast<float32>(centerMesh.Y),
                        static_cast<float32>(centerMesh.Z)};
    }
    math::Vector3 radiance = materialOrNull->Emission;
    if (materialOrNull->HasEmissionPower == true &&
        graphics::renderer::ResolveMeshEmissionPower(materialOrNull->Emission,
                                                     materialOrNull->EmissionPower,
                                                     areaWorld,
                                                     materialOrNull->IsEmissionTwoSided,
                                                     radiance) != graphics::rhi::RasterStatus::Ready)
    {
        outError = QStringLiteral("Reduce the fixture's authored emission power or increase its surface area.");
        return false;
    }
    radiance = math::Hadamard(radiance, surface.EmissionMapMean);
    const float32 peak = math::Max(radiance.X, math::Max(radiance.Y, radiance.Z));
    const math::Vector3 hue = peak > 0 ? radiance / peak : math::Vector3{1, 1, 1};
    // A spot starts at the surface's on-axis intensity. A point distributes the
    // Lambertian flux (pi × area × luminance per side) over the full sphere.
    constexpr float64 POINT_FLUX_DISTRIBUTION = 0.25;
    const float64 sides = materialOrNull->IsEmissionTwoSided == true ? 2 : 1;
    const float64 intensity =
        static_cast<float64>(peak) * areaWorld * (isSpot == true ? 1 : POINT_FLUX_DISTRIBUTION * sides);
    QJsonObject light = MakeDefaultValues(inoutWorld, QStringLiteral("light"));
    light.insert(QStringLiteral("kind"), isSpot == true ? QStringLiteral("spot") : QStringLiteral("point"));
    light.insert(WORLD_LIGHT_FIXTURE_MESH, meshId);
    light.insert(QStringLiteral("r"), static_cast<float64>(hue.X));
    light.insert(QStringLiteral("g"), static_cast<float64>(hue.Y));
    light.insert(QStringLiteral("b"), static_cast<float64>(hue.Z));
    light.insert(QStringLiteral("intensity"),
                 math::Min(intensity, static_cast<float64>(content::scene_format::MAX_LIGHT_INTENSITY)));

    QJsonObject transform = MakeDefaultValues(inoutWorld, QStringLiteral("transform"));
    transform.insert(QStringLiteral("x"), static_cast<float64>(positionMesh.X));
    transform.insert(QStringLiteral("y"), static_cast<float64>(positionMesh.Y));
    transform.insert(QStringLiteral("z"), static_cast<float64>(positionMesh.Z));
    if (isSpot == true)
    {
        const float32 horizontal = math::Length(math::Vector2{directionMesh.X, directionMesh.Z});
        transform.insert(QStringLiteral("rx"),
                         static_cast<float64>(math::RadiansToDegrees(math::Atan2(directionMesh.Y, horizontal))));
        transform.insert(QStringLiteral("ry"),
                         horizontal > 0 ? static_cast<float64>(
                                              math::RadiansToDegrees(math::Atan2(-directionMesh.X, -directionMesh.Z)))
                                        : 0);
    }

    const QString name = entity.value(QStringLiteral("name")).toString();
    const QString kindSuffix = isSpot == true ? QStringLiteral(" Spotlight") : QStringLiteral(" Point Light");
    const QJsonArray entities = inoutWorld.Draft().value(QStringLiteral("entities")).toArray();
    QSet<QString> names;
    for (const QJsonValue entry : entities)
    {
        names.insert(entry.toObject().value(QStringLiteral("name")).toString());
    }
    QString lightName;
    for (qsizetype number = 1; lightName.isEmpty() == true || names.contains(lightName) == true; ++number)
    {
        const QString suffix = number == 1 ? kindSuffix : kindSuffix + QStringLiteral(" %1").arg(number);
        const qsizetype maxFixtureNameBytes = WorldDocument::MAX_NAME_BYTES - suffix.toUtf8().size();
        lightName = name;
        while (lightName.toUtf8().size() > maxFixtureNameBytes)
        {
            lightName.chop(lightName.back().isLowSurrogate() == true ? 2 : 1);
        }
        lightName = lightName.trimmed() + suffix;
    }
    WorldDocument staged = inoutWorld;
    placement.insert(QStringLiteral("emission_mode"), QStringLiteral("display_only"));
    QString lightId;
    if (staged.Edit(meshId, entity.value(QStringLiteral("components")).toObject(), name, outError, &placement) ==
            false ||
        staged.CreateEntity(entropy,
                            outError,
                            lightName,
                            lightId,
                            {{QStringLiteral("transform"), transform}, {QStringLiteral("light"), light}}) == false ||
        inoutWorld.Restore(staged.Draft(), outError, "Add Substitute Light") == false)
    {
        return false;
    }
    outId = lightId;
    return true;
}

QString GetWorldAtmosphereComponentId()
{
    return QStringLiteral("atmosphere");
}
bool IsWorldAtmosphereLightField(const QString& component, const QString& field)
{
    return component == GetWorldAtmosphereComponentId() &&
           (field == QStringLiteral("sun") || field == QStringLiteral("moon"));
}
QJsonArray FindWorldAtmosphereEntities(const QJsonObject& document)
{
    const QString component = GetWorldAtmosphereComponentId();
    QJsonArray atmospheres;
    for (const QJsonValue value : document.value(QStringLiteral("entities")).toArray())
    {
        if (value.toObject().value(QStringLiteral("components")).toObject().contains(component) == true)
        {
            atmospheres.append(value);
        }
    }
    return atmospheres;
}
bool IsWorldAtmosphereLight(const QJsonObject& entity)
{
    return entity.value(QStringLiteral("components"))
               .toObject()
               .value(QStringLiteral("light"))
               .toObject()
               .value(QStringLiteral("kind"))
               .toString() == QStringLiteral("directional");
}
bool CreateWorldObject(WorldDocument& inoutWorld,
                       const foundation::identity::EntropySource& entropy,
                       const QString& preset,
                       QString& outId,
                       QString& outError)
{
    if (preset == QStringLiteral("Luminaire"))
    {
        // Facing down above a primitive at the origin.
        constexpr WorldLuminairePlacement ABOVE_ORIGIN
        {
            .PositionWorld = {0, 2, 0},
            .RotationDegrees = {WORLD_LUMINAIRE_DOWNWARD_DEGREES, 0, 0},
            .HalfExtentWorld = WORLD_LUMINAIRE_DEFAULT_HALF_EXTENT,
        };
        return CreateWorldLuminaire(inoutWorld, entropy, ABOVE_ORIGIN, outId, outError);
    }
    if (preset == QStringLiteral("Aperture Slit"))
    {
        if (inoutWorld.HasBuiltInAperture() == false)
        {
            outError = QStringLiteral("Aperture presets require the default World schema.");
            return false;
        }
        // A screen at the origin facing +Z, with the schema's default opening.
        const QString component = GetApertureComponentId();
        return inoutWorld.CreateEntity(
            entropy,
            outError,
            preset,
            outId,
            QJsonObject{{QStringLiteral("transform"), MakeDefaultValues(inoutWorld, QStringLiteral("transform"))},
                        {component, MakeDefaultValues(inoutWorld, component)}},
            "Add Aperture Slit");
    }
    if (IsBuiltInWorld(inoutWorld) == false)
    {
        outError = QStringLiteral("World object presets require the default World schema.");
        return false;
    }
    if (preset == QStringLiteral("Absorbing Medium"))
    {
        // A 1 m box at the origin with the schema's default absorption; Validate refuses a second medium.
        const QString component = GetAbsorbingMediumComponentId();
        const QString transform = QStringLiteral("transform");
        return inoutWorld.CreateEntity(entropy,
                                       outError,
                                       preset,
                                       outId,
                                       QJsonObject{{transform, MakeDefaultValues(inoutWorld, transform)},
                                                   {component, MakeDefaultValues(inoutWorld, component)}},
                                       "Add Absorbing Medium");
    }
    if (preset == QStringLiteral("Atmosphere"))
    {
        const QString component = GetWorldAtmosphereComponentId();
        const QString transform = QStringLiteral("transform");
        return inoutWorld.CreateEntity(entropy,
                                       outError,
                                       preset,
                                       outId,
                                       QJsonObject{{transform, MakeDefaultValues(inoutWorld, transform)},
                                                   {component, MakeDefaultValues(inoutWorld, component)}},
                                       "Add Atmosphere");
    }
    if (preset == QStringLiteral("GI Probe Volume"))
    {
        const QString component = GetGiProbeVolumeComponentId();
        // The Transform scale is the volume's size: a new volume spans the default probes at the default spacing.
        QJsonObject transform = MakeDefaultValues(inoutWorld, QStringLiteral("transform"));
        for (const QString& scaleKey : {QStringLiteral("sx"), QStringLiteral("sy"), QStringLiteral("sz")})
        {
            transform.insert(scaleKey, DEFAULT_GI_PROBE_VOLUME_SIZE_METRES);
        }
        return inoutWorld.CreateEntity(entropy,
                                       outError,
                                       preset,
                                       outId,
                                       QJsonObject{{QStringLiteral("transform"), transform},
                                                   {component, MakeDefaultValues(inoutWorld, component)}},
                                       "Add GI Probe Volume");
    }
    if (preset == QStringLiteral("First Person Player"))
    {
        const QString component = QStringLiteral("firstPersonPlayer");
        return inoutWorld.CreateEntity(entropy,
                                       outError,
                                       preset,
                                       outId,
                                       QJsonObject{{QStringLiteral("transform"), MakeFirstPersonTransform(inoutWorld)},
                                                   {component, MakeDefaultValues(inoutWorld, component)}},
                                       "Add First Person Player");
    }
    const bool isGeometry =
        preset == QStringLiteral("Cube") || preset == QStringLiteral("Plane") || preset == QStringLiteral("Sphere");
    const bool isLight = preset == QStringLiteral("Point Light") || preset == QStringLiteral("Spot Light") ||
                         preset == QStringLiteral("Directional Light");
    if (isGeometry == false && isLight == false)
    {
        outError = QStringLiteral("Unknown World object preset.");
        return false;
    }
    const QString component = isGeometry == true ? QStringLiteral("renderable") : QStringLiteral("light");
    QJsonObject values = MakeDefaultValues(inoutWorld, component);
    if (isGeometry == true)
    {
        values.insert(QStringLiteral("mesh"), QStringLiteral("mesh.") + preset.toLower());
    }
    else
    {
        values.insert(QStringLiteral("kind"), preset.section(QLatin1Char(' '), 0, 0).toLower());
    }
    QJsonObject transform = MakeDefaultValues(inoutWorld, QStringLiteral("transform"));
    if (isLight == true)
    {
        // Place the light above and in front of a primitive at the origin.
        transform.insert(QStringLiteral("y"), 2);
        transform.insert(QStringLiteral("z"), 2);
        constexpr foundation::int32 LIGHT_DOWNWARD_DEGREES = -45;
        transform.insert(QStringLiteral("rx"), LIGHT_DOWNWARD_DEGREES);
    }
    return inoutWorld.CreateEntity(entropy,
                                   outError,
                                   preset,
                                   outId,
                                   QJsonObject{{QStringLiteral("transform"), transform}, {component, values}},
                                   isLight == true ? "Add Light" : "Add Object");
}
} // namespace ludus::editor
