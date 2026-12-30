#include "internal/builtin_world.h"
#include "internal/render_scene.h"
#include "internal/render_scene_limits.h"
#include "internal/world_absorbing_medium.h"
#include "internal/world_aperture.h"
#include "internal/world_document.h"
#include "internal/world_probe_volume.h"
#include "internal/world_renderable.h"
#include "internal/world_terrain.h"
#include "internal/world_virtual_detector.h"
#include "internal/world_visibility.h"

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
QString GetAlwaysLoadedComponentId()
{
    return QStringLiteral("alwaysLoaded");
}
bool CanAttachWorldStaticCollider(const QJsonObject& entity)
{
    const QJsonObject components = entity.value(QStringLiteral("components")).toObject();
    return components.contains(GetStaticColliderComponentId()) == false &&
           (ReadWorldRenderable(entity).Source != WorldRenderableSource::None ||
            components.contains(GetTerrainComponentId()) == true ||
            components.contains(GetVoxelComponentId()) == true ||
            components.contains(GetApertureComponentId()) == true);
}
QSet<QString> GetWorldStaticColliderEntityIds(const WorldDocument& world)
{
    QSet<QString> ids;
    if (world.HasBuiltInSchema() == false)
    {
        return ids;
    }
    const QString component = GetStaticColliderComponentId();
    // A hidden mesh is not in the game, so it does not collide either.
    const QSet<QString> hiddenSceneEntities = GetHiddenSceneEntityKeys(world.Draft());
    for (const QJsonValue value : world.Draft().value(QStringLiteral("entities")).toArray())
    {
        const QJsonObject entity = value.toObject();
        const WorldEntityVisibility visibility = GetWorldEntityVisibility(world, entity, {}, hiddenSceneEntities);
        if (entity.value(QStringLiteral("components")).toObject().contains(component) == true &&
            (visibility == WorldEntityVisibility::Visible || visibility == WorldEntityVisibility::NotApplicable))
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
namespace
{
const PreviewObject* FindFixtureObjectOrNull(const RenderScene& presented, const QString& meshId)
{
    for (const PreviewObject& object : presented.Objects)
    {
        if (object.Id == meshId)
        {
            return &object;
        }
    }
    return nullptr;
}

void WriteLightAim(math::Vector3 directionParent, QJsonObject& inoutTransform)
{
    using namespace foundation;
    const float32 rollDegrees = static_cast<float32>(inoutTransform.value(QStringLiteral("rz")).toDouble());
    math::Quaternion undoRoll;
    static_cast<void>(math::TryFromAxisAngle({0, 0, 1}, -math::DegreesToRadians(rollDegrees), undoRoll));
    directionParent = math::Rotate(undoRoll, directionParent);
    const float32 horizontal = math::Length(math::Vector2{directionParent.X, directionParent.Z});
    inoutTransform.insert(QStringLiteral("rx"),
                          static_cast<float64>(math::RadiansToDegrees(math::Atan2(directionParent.Y, horizontal))));
    inoutTransform.insert(QStringLiteral("ry"),
                          horizontal > 0 ? static_cast<float64>(math::RadiansToDegrees(
                                               math::Atan2(-directionParent.X, -directionParent.Z)))
                                         : 0);
}
} // namespace

bool CanLinkWorldSubstituteLight(const QJsonObject& entity)
{
    const QJsonObject components = entity.value(QStringLiteral("components")).toObject();
    const QString kind = components.value(QStringLiteral("light")).toObject().value(QStringLiteral("kind")).toString();
    return HasWorldSceneSlot(entity) == false && components.value(QStringLiteral("transform")).isObject() == true &&
           (kind == QStringLiteral("point") || kind == QStringLiteral("spot"));
}

bool RebaseWorldLightTransform(const RenderScene& presented,
                               const QString& oldFixture,
                               const QString& newFixture,
                               bool isSpot,
                               QJsonObject& inoutTransform,
                               QString& outError)
{
    using namespace foundation;
    if (oldFixture == newFixture)
    {
        return true;
    }
    math::Affine3 oldParentToWorld;
    if (oldFixture.isEmpty() == false)
    {
        const PreviewObject* oldParentOrNull = FindFixtureObjectOrNull(presented, oldFixture);
        if (oldParentOrNull == nullptr)
        {
            outError = QStringLiteral("Load the current fixture mesh before changing the light’s attachment.");
            return false;
        }
        oldParentToWorld = oldParentOrNull->Transform;
    }
    math::Affine3 worldToNewParent;
    if (newFixture.isEmpty() == false)
    {
        const PreviewObject* newParentOrNull = FindFixtureObjectOrNull(presented, newFixture);
        if (newParentOrNull == nullptr ||
            math::TryInverse(newParentOrNull->Transform, worldToNewParent) != math::MathStatus::Success)
        {
            outError = QStringLiteral("Load the new fixture mesh and give it a nonsingular transform, then retry.");
            return false;
        }
    }
    const math::Affine3 oldParentToNewParent = math::Compose(worldToNewParent, oldParentToWorld);
    using namespace Qt::StringLiterals;
    const auto readNumber = [&inoutTransform](QLatin1StringView key) {
        return static_cast<float32>(inoutTransform.value(key).toDouble());
    };
    const math::Vector3 positionNewParent =
        math::TransformPoint(oldParentToNewParent, {readNumber("x"_L1), readNumber("y"_L1), readNumber("z"_L1)});
    if (isSpot == true)
    {
        math::Quaternion rotationX;
        math::Quaternion rotationY;
        math::Quaternion rotationZ;
        static_cast<void>(math::TryFromAxisAngle({1, 0, 0}, math::DegreesToRadians(readNumber("rx"_L1)), rotationX));
        static_cast<void>(math::TryFromAxisAngle({0, 1, 0}, math::DegreesToRadians(readNumber("ry"_L1)), rotationY));
        static_cast<void>(math::TryFromAxisAngle({0, 0, 1}, math::DegreesToRadians(readNumber("rz"_L1)), rotationZ));
        const math::Vector3 directionOldParent = math::Rotate(rotationZ * rotationY * rotationX, {0, 0, -1});
        math::Vector3 directionNewParent;
        if (math::TryNormalize(math::TransformVector(oldParentToNewParent, directionOldParent), directionNewParent) !=
            math::MathStatus::Success)
        {
            outError = QStringLiteral("Use a nonsingular fixture transform before attaching the spotlight.");
            return false;
        }
        WriteLightAim(directionNewParent, inoutTransform);
    }
    inoutTransform.insert(QStringLiteral("x"), static_cast<float64>(positionNewParent.X));
    inoutTransform.insert(QStringLiteral("y"), static_cast<float64>(positionNewParent.Y));
    inoutTransform.insert(QStringLiteral("z"), static_cast<float64>(positionNewParent.Z));
    return true;
}

bool LinkWorldSubstituteLights(WorldDocument& inoutWorld,
                               const RenderScene& presented,
                               const QString& meshId,
                               const QStringList& lightIds,
                               QString& outError)
{
    if (lightIds.isEmpty() == true)
    {
        outError = QStringLiteral("Select at least one Point Light or Spotlight.");
        return false;
    }
    const QJsonObject mesh = inoutWorld.Entity(meshId);
    QJsonObject placement = ReadWorldSceneSlot(mesh);
    const resources::SceneMaterial* materialOrNull = GetSceneObjectMaterialOrNull(presented, meshId);
    if (inoutWorld.HasBuiltInSchema() == false || placement.isEmpty() == true || materialOrNull == nullptr ||
        materialOrNull->Emission == math::Vector3{} ||
        materialOrNull->Scattering.Model == content::scene_format::MaterialModel::Unresolved)
    {
        outError = QStringLiteral("Select a loaded mesh with a resolved emissive material in a default World.");
        return false;
    }
    QJsonObject candidate = inoutWorld.Draft();
    QJsonArray entities = candidate.value(QStringLiteral("entities")).toArray();
    QSet<QString> remaining(lightIds.cbegin(), lightIds.cend());
    for (qsizetype index = 0; index < entities.size(); ++index)
    {
        QJsonObject entity = entities[index].toObject();
        const QString id = inoutWorld.GetEntityKey(entity);
        if (id == meshId)
        {
            placement.insert(QStringLiteral("emission_mode"), QStringLiteral("display_only"));
            WriteWorldSceneSlot(entity, placement);
            entities[index] = entity;
        }
        if (remaining.remove(id) == false)
        {
            continue;
        }
        const QString name = entity.value(QStringLiteral("name")).toString();
        if (CanLinkWorldSubstituteLight(entity) == false)
        {
            outError = QStringLiteral("“%1” is no longer a Point Light or Spotlight. Change the selection.").arg(name);
            return false;
        }
        QJsonObject components = entity.value(QStringLiteral("components")).toObject();
        QJsonObject light = components.value(QStringLiteral("light")).toObject();
        const QString oldFixture = light.value(WORLD_LIGHT_FIXTURE_MESH).toString();
        if (oldFixture == meshId)
        {
            continue;
        }
        QJsonObject transform = components.value(QStringLiteral("transform")).toObject();
        if (RebaseWorldLightTransform(presented,
                                      oldFixture,
                                      meshId,
                                      light.value(QStringLiteral("kind")) == QJsonValue(QStringLiteral("spot")),
                                      transform,
                                      outError) == false)
        {
            outError = QStringLiteral("%1. %2").arg(name, outError);
            return false;
        }
        light.insert(WORLD_LIGHT_FIXTURE_MESH, meshId);
        components.insert(QStringLiteral("light"), light);
        components.insert(QStringLiteral("transform"), transform);
        entity.insert(QStringLiteral("components"), components);
        entities[index] = entity;
    }
    if (remaining.isEmpty() == false)
    {
        outError = QStringLiteral("A selected light no longer exists. Cancel and reopen the list.");
        return false;
    }
    candidate.insert(QStringLiteral("entities"), entities);
    return inoutWorld.Restore(candidate,
                              outError,
                              lightIds.size() == 1 ? "Link Existing Light" : "Link Existing Lights");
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
    QJsonObject placement = ReadWorldSceneSlot(entity);
    const PreviewObject* objectOrNull = FindFixtureObjectOrNull(presented, meshId);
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
    radiance = math::Hadamard(radiance, ComputeEmissionMapMean(presented, object));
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
        WriteLightAim(directionMesh, transform);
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

QString GetVoxelComponentId()
{
    return QStringLiteral("voxel");
}
QString GetGeneratedHumanComponentId()
{
    return QStringLiteral("generatedHuman");
}
QString GetDistanceFieldComponentId()
{
    return QStringLiteral("distanceField");
}
QString GetAnalyticSurfaceComponentId()
{
    return QStringLiteral("analyticSurface");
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
    if (preset == QStringLiteral("Hinge") && inoutWorld.HasBuiltInSchema() == true)
    {
        const QString transform = QStringLiteral("transform");
        return inoutWorld.CreateEntity(entropy,
                                       outError,
                                       preset,
                                       outId,
                                       {{transform, MakeDefaultValues(inoutWorld, transform)}},
                                       "Add Hinge");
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
    if (preset == QStringLiteral("Voxel Grid"))
    {
        if (inoutWorld.HasBuiltInSchema() == false)
        {
            outError = QStringLiteral("Use the default World schema to place a Voxel Grid.");
            return false;
        }
        const QString component = GetVoxelComponentId();
        return inoutWorld.CreateEntity(
            entropy,
            outError,
            preset,
            outId,
            QJsonObject{{QStringLiteral("transform"), MakeDefaultValues(inoutWorld, QStringLiteral("transform"))},
                        {component, MakeDefaultValues(inoutWorld, component)}},
            "Add Voxel Grid");
    }
    if (preset == QStringLiteral("Generated Human"))
    {
        if (inoutWorld.HasBuiltInSchema() == false)
        {
            outError = QStringLiteral("Use the default World schema to place a Generated Human.");
            return false;
        }
        const QString component = GetGeneratedHumanComponentId();
        return inoutWorld.CreateEntity(
            entropy,
            outError,
            preset,
            outId,
            QJsonObject{{QStringLiteral("transform"), MakeDefaultValues(inoutWorld, QStringLiteral("transform"))},
                        {component, MakeDefaultValues(inoutWorld, component)}},
            "Add Generated Human");
    }
    if (preset == QStringLiteral("Distance Field"))
    {
        if (inoutWorld.HasBuiltInSchema() == false)
        {
            outError = QStringLiteral("Use the default World schema to place a Distance Field.");
            return false;
        }
        const QString component = GetDistanceFieldComponentId();
        const QJsonObject field = MakeDefaultValues(inoutWorld, component);
        QJsonObject transform = MakeDefaultValues(inoutWorld, QStringLiteral("transform"));
        // Rest the rounded box on the origin.
        transform.insert(QStringLiteral("y"),
                         field.value(QStringLiteral("halfY")).toDouble() +
                             field.value(QStringLiteral("radius")).toDouble());
        return inoutWorld.CreateEntity(entropy,
                                       outError,
                                       preset,
                                       outId,
                                       QJsonObject{{QStringLiteral("transform"), transform}, {component, field}},
                                       "Add Distance Field");
    }
    if (preset == QStringLiteral("Virtual Detector"))
    {
        if (inoutWorld.HasBuiltInSchema() == false)
        {
            outError = QStringLiteral("Use the default World schema to place a Virtual Detector.");
            return false;
        }
        // One metre behind the Analytic Half-Plane preset, where the window crosses the shadow boundary of the
        // Directional Light and Point Light presets.
        const QString component = GetVirtualDetectorComponentId();
        QJsonObject transform = MakeDefaultValues(inoutWorld, QStringLiteral("transform"));
        transform.insert(QStringLiteral("z"), -1);
        return inoutWorld.CreateEntity(entropy,
                                       outError,
                                       preset,
                                       outId,
                                       QJsonObject{{QStringLiteral("transform"), transform},
                                                   {component, MakeDefaultValues(inoutWorld, component)}},
                                       "Add Virtual Detector");
    }
    if (preset == QStringLiteral("Analytic Half-Plane") || preset == QStringLiteral("Analytic Planar Mask"))
    {
        if (inoutWorld.HasBuiltInSchema() == false)
        {
            outError = QStringLiteral("Analytic surface presets require the default World schema.");
            return false;
        }
        // Upright at the origin: the edges are vertical and the front faces +Z. The half-plane covers positive X, and
        // the mask is a 50 mm slit, the component's default openings.
        const bool isMask = preset == QStringLiteral("Analytic Planar Mask");
        const QString component = GetAnalyticSurfaceComponentId();
        QJsonObject surface = MakeDefaultValues(inoutWorld, component);
        surface.insert(QStringLiteral("shape"),
                       isMask == true ? QStringLiteral("planarMask") : QStringLiteral("halfPlane"));
        return inoutWorld.CreateEntity(
            entropy,
            outError,
            preset,
            outId,
            QJsonObject{{QStringLiteral("transform"), MakeDefaultValues(inoutWorld, QStringLiteral("transform"))},
                        {component, surface}},
            isMask == true ? "Add Analytic Planar Mask" : "Add Analytic Half-Plane");
    }
    if (preset == QStringLiteral("Analytic Sphere") || preset == QStringLiteral("Analytic Plane"))
    {
        if (inoutWorld.HasBuiltInSchema() == false)
        {
            outError = QStringLiteral("Analytic surface presets require the default World schema.");
            return false;
        }
        const bool isPlane = preset == QStringLiteral("Analytic Plane");
        const QString component = GetAnalyticSurfaceComponentId();
        QJsonObject transform = MakeDefaultValues(inoutWorld, QStringLiteral("transform"));
        QJsonObject surface = MakeDefaultValues(inoutWorld, component);
        surface.insert(QStringLiteral("shape"), isPlane == true ? QStringLiteral("plane") : QStringLiteral("sphere"));
        if (isPlane == true)
        {
            // A plane's front is its local +Z: turn it up, so that the preset is a floor.
            constexpr foundation::float64 UPWARD_DEGREES = -90;
            transform.insert(QStringLiteral("rx"), UPWARD_DEGREES);
        }
        else
        {
            // The scale is the radius: a 1 m ball resting on the origin.
            constexpr foundation::float64 RADIUS_METRES = 0.5;
            transform.insert(QStringLiteral("y"), RADIUS_METRES);
            for (const QString& scaleKey : {QStringLiteral("sx"), QStringLiteral("sy"), QStringLiteral("sz")})
            {
                transform.insert(scaleKey, RADIUS_METRES);
            }
        }
        return inoutWorld.CreateEntity(entropy,
                                       outError,
                                       preset,
                                       outId,
                                       QJsonObject{{QStringLiteral("transform"), transform}, {component, surface}},
                                       isPlane == true ? "Add Analytic Plane" : "Add Analytic Sphere");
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
    const QString component = isGeometry == true ? GetWorldRenderableComponentId() : QStringLiteral("light");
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
