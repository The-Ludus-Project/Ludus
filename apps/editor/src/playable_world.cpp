#include "internal/playable_world.h"

#include "internal/builtin_world.h"
#include "internal/cooked_world_lighting.h"
#include "internal/project_files.h"
#include "internal/render_scene.h"
#include "internal/world_ambience.h"
#include "internal/world_celestial_light.h"
#include "internal/world_climate.h"
#include "internal/world_document.h"
#include "internal/world_foliage_cook.h"
#include "internal/world_light_flicker.h"
#include "internal/world_play_behavior.h"
#include "internal/world_play_sequence.h"
#include "internal/world_play_voxel.h"
#include "internal/world_probe_volume.h"
#include "internal/world_terrain.h"
#include "internal/world_weather_start.h"

#include <ludus/foundation/base/core.h>

#include <ludus/content/scene_cook/scene_assets.h>

#include <ludus/content/scene_format/cooked_world_lighting.h>
#include <ludus/content/scene_format/playable_world.h>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/graphics/renderer/atmosphere.hpp>

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSaveFile>
#include <QSet>

namespace ludus::editor
{
namespace
{
using namespace Qt::StringLiterals;
namespace cook = content::scene_cook;
using namespace foundation;

bool CheckCancellation(const cook::Cancellation* cancelOrNull, QString& outError)
{
    if (cancelOrNull != nullptr && cancelOrNull->Requested != nullptr &&
        cancelOrNull->Requested(cancelOrNull->ContextOrNull) == true)
    {
        outError = QStringLiteral("World preparation cancelled.");
        return false;
    }
    return true;
}
QString ComputeDigest(const QByteArray& bytes)
{
    return QString::fromLatin1(QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex());
}

bool AssembleImports(const QString& root,
                     const QJsonObject& level,
                     const cook::Cancellation* cancelOrNull,
                     cook::EditorSceneResult& outResult,
                     QString& outError)
{
    const QByteArray project = root.toUtf8();
    const QByteArray encoded = QJsonDocument(level).toJson(QJsonDocument::Compact);
    cook::EditorSceneRequest request;
    request.Root = {project.constData(), static_cast<usize>(project.size())};
    request.Level = {reinterpret_cast<const uint8*>(encoded.constData()), static_cast<usize>(encoded.size())};
    request.ShouldVerifySourceInputs = true;
    cook::AssetOptions options;
    options.CancelOrNull = cancelOrNull;
    cook::AssetError error;
    if (cook::OperateEditorScene(request, options, outResult, error) == false)
    {
        outError =
            QStringLiteral("Check the World imports %1 and reimport the affected asset. %2")
                .arg(QString::fromUtf8(
                         QJsonDocument(level.value("imports"_L1).toArray()).toJson(QJsonDocument::Compact)),
                     // NOLINTNEXTLINE(bugprone-suspicious-stringview-data-usage): the message length is passed.
                     QString::fromUtf8(error.Message.View().data(), static_cast<qsizetype>(error.Message.Length)));
        return false;
    }
    return true;
}
QJsonArray MakeVector(math::Vector3 value)
{
    return {static_cast<float64>(value.X), static_cast<float64>(value.Y), static_cast<float64>(value.Z)};
}
QJsonObject EncodeAtmosphere(const graphics::renderer::AtmosphereDescription& sky)
{
    const graphics::renderer::CelestialBackgroundDescription& celestial = sky.Celestial;
    QJsonArray planets;
    for (const graphics::renderer::PlanetBackgroundDescription& planet : celestial.Planets)
    {
        planets.append(QJsonObject{{"directionWorld"_L1, MakeVector(planet.DirectionWorld)},
                                   {"illuminance"_L1, MakeVector(planet.Illuminance)}});
    }
    const graphics::renderer::FogDescription& fog = sky.Fog;
    const auto encodeBox = [](const graphics::renderer::FogBox& box) {
        return QJsonObject{{"centerWorld"_L1, MakeVector(box.CenterWorld)},
                           {"halfSizeWorld"_L1, MakeVector(box.HalfSizeWorld)}};
    };
    const QJsonObject fogData{{"shouldUseClimate"_L1, fog.ShouldUseClimate},
                              {"heightExtinctionPerMetre"_L1, fog.HeightExtinctionPerMetre},
                              {"scaleHeightMetres"_L1, fog.ScaleHeightMetres},
                              {"localExtinctionPerMetre"_L1, fog.LocalExtinctionPerMetre},
                              {"albedo"_L1, fog.Albedo},
                              {"volume"_L1, encodeBox(fog.Volume)},
                              {"shelter"_L1, encodeBox(fog.Shelter)},
                              {"blocker"_L1, encodeBox(fog.Blocker)},
                              {"secondBlocker"_L1, encodeBox(fog.SecondBlocker)},
                              {"lightPositionWorld"_L1, MakeVector(fog.LightPositionWorld)},
                              {"lightIntensity"_L1, MakeVector(fog.LightIntensity)},
                              {"lightRangeMetres"_L1, fog.LightRangeMetres}};
    const graphics::renderer::CloudLayerDescription& clouds = sky.Clouds;
    const QJsonObject cloudLayer{{"enabled"_L1, clouds.IsEnabled},
                                 {"baseMetres"_L1, clouds.BaseHeightMetres},
                                 {"thicknessMetres"_L1, clouds.ThicknessMetres},
                                 {"sizeXMetres"_L1, clouds.SizeXMetres},
                                 {"sizeZMetres"_L1, clouds.SizeZMetres},
                                 {"edgeFadeMetres"_L1, clouds.EdgeFadeMetres},
                                 {"density"_L1, clouds.Density},
                                 {"extinctionPerMetre"_L1, clouds.ExtinctionPerMetre},
                                 {"albedo"_L1, clouds.SingleScatteringAlbedo},
                                 {"phaseAsymmetry"_L1, clouds.PhaseAsymmetry},
                                 {"axisXWorld"_L1, MakeVector(clouds.AxisXWorld)},
                                 {"weather"_L1,
                                  QJsonObject{{"enabled"_L1, clouds.Weather.IsEnabled},
                                              {"coverage"_L1, clouds.Weather.Coverage},
                                              {"type"_L1, clouds.Weather.Type},
                                              {"featureMetres"_L1, clouds.Weather.FeatureSizeMetres}}}};
    const graphics::renderer::AuroraLayerDescription& aurora = sky.Aurora;
    const QJsonObject auroraLayer{{"enabled"_L1, aurora.IsEnabled},
                                  {"emissionPerMetre"_L1, aurora.EmissionPerMetre},
                                  {"timeSeconds"_L1, aurora.TimeSeconds},
                                  {"axisXWorld"_L1, MakeVector(aurora.AxisXWorld)}};
    return {{"enabled"_L1, sky.IsEnabled},
            {"anchorWorld"_L1, MakeVector(sky.SurfaceAnchorWorld)},
            {"upWorld"_L1, MakeVector(sky.SurfaceUpWorld)},
            {"toSunWorld"_L1, MakeVector(sky.DirectionToSunWorld)},
            {"solarIlluminance"_L1, MakeVector(sky.SolarIlluminance)},
            {"solarRadiusRadians"_L1, sky.SolarAngularRadiusRadians},
            {"sunSourceId"_L1, QString::number(sky.SunSourceId)},
            {"moonSourceId"_L1, QString::number(sky.MoonSourceId)},
            {"lunarIlluminance"_L1, MakeVector(sky.LunarIlluminance)},
            {"lightScene"_L1, sky.ShouldLightScene},
            {"celestialEnabled"_L1, celestial.IsEnabled},
            {"starRadiance"_L1, celestial.StarRadiance},
            {"toMoonWorld"_L1, MakeVector(celestial.DirectionToMoonWorld)},
            {"lunarPeakRadiance"_L1, MakeVector(celestial.LunarPeakRadiance)},
            {"lunarRadiusRadians"_L1, celestial.LunarAngularRadiusRadians},
            {"milkyWayRadiance"_L1, celestial.MilkyWayRadiance},
            {"galacticNorthWorld"_L1, MakeVector(celestial.GalacticNorthWorld)},
            {"galacticCenterWorld"_L1, MakeVector(celestial.GalacticCenterWorld)},
            {"toSunAtMoonWorld"_L1, MakeVector(celestial.DirectionToSunAtMoonWorld)},
            {"planets"_L1, planets},
            {"fog"_L1, fogData},
            {"clouds"_L1, cloudLayer},
            {"aurora"_L1, auroraLayer}};
}
/// The manifest's climate member: the World climate cooked to LUWTH, as lowercase hex with its SHA-256, or
/// null when the World has no climate. The player admits the bytes with the runtime's validating loader.
bool EncodeClimate(const WorldDocument& world, const QString& relativeWorld, QJsonValue& outClimate, QString& outError)
{
    const QJsonValue authored = world.Draft().value(WORLD_CLIMATE);
    if (authored.isUndefined() == true)
    {
        outClimate = QJsonValue::Null;
        return true;
    }
    foundation::Array<uint8> cooked;
    QString error;
    if (TryCookWorldClimate(authored, cooked, error) == false)
    {
        outError = QStringLiteral("%1: %2").arg(relativeWorld, error);
        return false;
    }
    const QByteArray bytes(reinterpret_cast<const char*>(cooked.GetData()), static_cast<qsizetype>(cooked.GetSize()));
    const QJsonObject climate{{"bytes"_L1, QString::fromLatin1(bytes.toHex())}, {"sha256"_L1, ComputeDigest(bytes)}};
    const QJsonValue rain = world.Draft().value(WORLD_RAIN);
    outClimate = rain.isUndefined() == true ? climate : QJsonObject{{"climate"_L1, climate}, {"rain"_L1, rain}};
    return true;
}

/// The manifest's starting weather: the state a session holds at the World's start, so Play loads it without a replay.
/// Undefined when the World starts at its climate's baseline.
bool EncodeWeatherStart(const WorldDocument& world,
                        const QString& relativeWorld,
                        QJsonValue& outStart,
                        QString& outError)
{
    outStart = QJsonValue::Undefined;
    if (world.Draft().contains(WORLD_WEATHER_START) == false)
    {
        return true;
    }
    gameplay::weather::WeatherSimulation simulation;
    foundation::Array<uint8> state;
    QString error;
    if (TryMountWorldStartWeather(world.Draft(), simulation, error) == false)
    {
        outError = QStringLiteral("%1: %2").arg(relativeWorld, error);
        return false;
    }
    if (simulation.TrySaveState(state) != gameplay::weather::WeatherSimulationStatus::Success)
    {
        outError = QStringLiteral("%1: the starting weather could not be stored. Choose it again in the Compare tab.")
                       .arg(relativeWorld);
        return false;
    }
    const QByteArray bytes(reinterpret_cast<const char*>(state.GetData()), static_cast<qsizetype>(state.GetSize()));
    outStart = QJsonObject{{"bytes"_L1, QString::fromLatin1(bytes.toHex())}, {"sha256"_L1, ComputeDigest(bytes)}};
    return true;
}

bool IsPlayableFluidPlane(BorrowedView<const math::Vector3> positionsMesh)
{
    if (positionsMesh.IsEmpty() == true)
    {
        return false;
    }
    math::Vector3 minimumMesh = positionsMesh[0];
    math::Vector3 maximumMesh = minimumMesh;
    for (const math::Vector3 positionMesh : positionsMesh)
    {
        minimumMesh = {math::Min(minimumMesh.X, positionMesh.X),
                       math::Min(minimumMesh.Y, positionMesh.Y),
                       math::Min(minimumMesh.Z, positionMesh.Z)};
        maximumMesh = {math::Max(maximumMesh.X, positionMesh.X),
                       math::Max(maximumMesh.Y, positionMesh.Y),
                       math::Max(maximumMesh.Z, positionMesh.Z)};
    }
    namespace format = content::scene_format;
    const math::Vector3 spanMesh = maximumMesh - minimumMesh;
    return spanMesh.Y <= format::PLAYABLE_FLUID_PLANE_TOLERANCE &&
           spanMesh.X >= format::MIN_PLAYABLE_FLUID_PLANE_SPAN && spanMesh.Z >= format::MIN_PLAYABLE_FLUID_PLANE_SPAN;
}

bool ExtractEntities(const WorldDocument& world,
                     QJsonArray& outEntities,
                     QJsonArray& outWarnings,
                     uint32& outManifestVersion,
                     QString& outError)
{
    bool hasSpawn = false;
    outManifestVersion = content::scene_format::PLAYABLE_WORLD_VERSION;
    for (const RasterPlayOmission& omission : CollectRasterPlayOmissions(world))
    {
        outWarnings.append(QStringLiteral("%1 / %2 is outside the built-in Raster player profile.")
                               .arg(omission.Entity, omission.Component));
    }
    for (const QJsonValue value : world.Draft().value("entities"_L1).toArray())
    {
        const QJsonObject entity = value.toObject();
        const QString key = world.GetEntityKey(entity);
        const QJsonObject components = entity.value("components"_L1).toObject();
        QJsonObject record{{"id"_L1, key}, {"name"_L1, entity.value("name"_L1)}};
        if (components.contains("firstPersonPlayer"_L1) == true)
        {
            gameplay::camera::CameraSample camera;
            float32 speed = 0;
            if (ReadWorldFirstPersonPlayer(world, key, camera, speed, outError) == false)
            {
                outError.prepend(key + QStringLiteral(": "));
                return false;
            }
            const math::Quaternion rotation = camera.Pose.Orientation;
            record.insert(
                "spawn"_L1,
                QJsonObject{
                    {"eyeWorld"_L1, QJsonArray{camera.Pose.Position.X, camera.Pose.Position.Y, camera.Pose.Position.Z}},
                    {"orientation"_L1,
                     QJsonArray{static_cast<float64>(rotation.X),
                                static_cast<float64>(rotation.Y),
                                static_cast<float64>(rotation.Z),
                                static_cast<float64>(rotation.W)}},
                    {"speed"_L1, speed}});
            hasSpawn = true;
        }
        if (components.contains("light"_L1) == true)
        {
            const QJsonObject light = MakeWorldLightValues(components.value("light"_L1).toObject(), world.Draft());
            const QJsonObject flicker = light.value(WORLD_LIGHT_FLICKER).toObject();
            if (flicker.contains(WORLD_LIGHT_FLICKER_INTENSITY_DISTRIBUTION) == true)
            {
                outManifestVersion = content::scene_format::PLAYABLE_WORLD_FLICKER_INTENSITY_VERSION;
            }
            else if (flicker.contains(WORLD_LIGHT_FLICKER_VARIANTS) == true &&
                     outManifestVersion < content::scene_format::PLAYABLE_WORLD_WEIGHTED_FLICKER_VERSION)
            {
                outManifestVersion = content::scene_format::PLAYABLE_WORLD_WEIGHTED_FLICKER_VERSION;
            }
            else if (flicker.isEmpty() == false && outManifestVersion == content::scene_format::PLAYABLE_WORLD_VERSION)
            {
                outManifestVersion = content::scene_format::PLAYABLE_WORLD_LIGHT_FLICKER_VERSION;
            }
            record.insert("light"_L1, light);
            record.insert("lightSourceId"_L1, QString::number(ComputeEntitySourceId(key)));
            record.insert("transform"_L1, components.value("transform"_L1));
        }
        if (components.contains(GetWorldAtmosphereComponentId()) == true)
        {
            record.insert("atmosphere"_L1, components.value(GetWorldAtmosphereComponentId()));
        }
        outEntities.append(record);
    }
    if (hasSpawn == false)
    {
        outError = QStringLiteral("Add a First Person Player with a Transform to this World.");
    }
    return hasSpawn;
}
/// Store the unsampled terms beside the shared observer. A light can start below the horizon with zero
/// baked intensity and still illuminate the World after sunrise.
bool EncodeDayNight(const RenderScene& scene, QJsonObject& inoutObserver, QString& outError)
{
    QJsonArray lights;
    for (const PreviewEarthLight& binding : scene.EarthLights)
    {
        if (binding.Properties.value("enabled"_L1).toBool() == false)
        {
            continue;
        }
        const graphics::renderer::DirectLight& light = binding.Authored;
        const foundation::math::Vector3 illuminance = light.Color * light.Intensity;
        lights.append(QJsonObject{
            {"sourceId"_L1, QString::number(light.SourceId)},
            {"isSun"_L1, binding.Properties.value(WORLD_CELESTIAL_DRIVER).toString() == WORLD_CELESTIAL_EARTH_SUN},
            {"manualPhotometry"_L1, binding.Properties.value(WORLD_CELESTIAL_MANUAL_PHOTOMETRY).toBool()},
            {"illuminance"_L1,
             QJsonArray{static_cast<float64>(illuminance.X),
                        static_cast<float64>(illuminance.Y),
                        static_cast<float64>(illuminance.Z)}}});
    }
    if (lights.isEmpty() == true)
    {
        outError = QStringLiteral("Enable an Earth Sun or Earth Moon directional light, or turn off Day–night cycle.");
        return false;
    }
    inoutObserver.insert("cycleLights"_L1, lights);
    inoutObserver.insert("moonSourceId"_L1, QString::number(scene.Atmosphere.MoonSourceId));
    return true;
}
/// Take the Generated Humans out of a World copy. Play lists them as left out, so their geometry must not ship and a
/// missing human file must not stop the game.
bool RemoveGeneratedHumans(WorldDocument& inoutWorld, QString& outError)
{
    const QString component = GetGeneratedHumanComponentId();
    const QJsonArray entities = inoutWorld.Draft().value("entities"_L1).toArray();
    for (const QJsonValue value : entities)
    {
        const QJsonObject entity = value.toObject();
        QJsonObject components = entity.value("components"_L1).toObject();
        if (components.contains(component) == false)
        {
            continue;
        }
        components.remove(component);
        const QString name = entity.value("name"_L1).toString();
        if (inoutWorld.Edit(inoutWorld.GetEntityKey(entity), components, name, outError) == false)
        {
            return false;
        }
    }
    return true;
}
} // namespace

QList<RasterPlayOmission> CollectRasterPlayOmissions(const WorldDocument& world)
{
    // The components the player's snapshot carries; ExtractEntities and the snapshot encoder read exactly these.
    const QSet<QString> supported{"transform"_L1,
                                  "light"_L1,
                                  "renderable"_L1,
                                  "firstPersonPlayer"_L1,
                                  "flashlight"_L1,
                                  QString::fromLatin1(content::scene_format::PLAYABLE_INTERACT_BEHAVIOR.data()),
                                  QString::fromLatin1(content::scene_format::PLAYABLE_FLUID_SURFACE.data()),
                                  QString::fromLatin1(content::scene_format::PLAYABLE_INTERACT_SEQUENCE.data()),
                                  QString::fromLatin1(content::scene_format::PLAYABLE_ON_INTERACT.data()),
                                  GetStaticColliderComponentId(),
                                  // Drawn as chunk meshes; a Static Collider also ships its cells.
                                  GetVoxelComponentId(),
                                  // Play loads the whole World, so every entity is already always loaded.
                                  GetAlwaysLoadedComponentId(),
                                  GetWorldAtmosphereComponentId()};
    const bool shouldShipLighting =
        world.Draft().value(QLatin1StringView(content::scene_format::WORLD_COOKED_LIGHTING)).toBool();
    QHash<QString, QString> labels;
    for (const QJsonValue component : world.Schema().value("components"_L1).toArray())
    {
        const QJsonObject definition = component.toObject();
        labels.insert(definition.value("id"_L1).toString(), definition.value("label"_L1).toString());
    }
    QList<RasterPlayOmission> omissions;
    for (const QJsonValue value : world.Draft().value("entities"_L1).toArray())
    {
        const QJsonObject entity = value.toObject();
        const QJsonObject components = entity.value("components"_L1).toObject();
        for (const QString& component : components.keys())
        {
            if (supported.contains(component) == true ||
                (shouldShipLighting == true &&
                 (component == GetGiProbeVolumeComponentId() || component == GetGiProbeReceiverComponentId())))
            {
                continue;
            }
            const QString label = labels.value(component);
            omissions.append(
            {
                .Entity = world.GetEntityKey(entity),
                .EntityName = entity.value("name"_L1).toString(),
                .Component = component,
                .ComponentLabel = label.isEmpty() == true ? component : label,
            });
        }
    }
    return omissions;
}

QString DescribeRasterPlayOmissions(const QString& worldName, const QList<RasterPlayOmission>& omissions)
{
    if (omissions.isEmpty() == true)
    {
        return {};
    }
    // Enough names to recognize the content; the count covers the rest, and Output lists every one.
    constexpr qsizetype MAX_NAMED_OMISSIONS = 3;
    QStringList named;
    for (qsizetype i = 0; i < omissions.size() && i < MAX_NAMED_OMISSIONS; ++i)
    {
        const RasterPlayOmission& omission = omissions[i];
        named.append(QStringLiteral("%1 on %2")
                         .arg(omission.ComponentLabel,
                              omission.EntityName.isEmpty() == true ? omission.Entity : omission.EntityName));
    }
    QString list = named.join(QStringLiteral(", "));
    if (omissions.size() > MAX_NAMED_OMISSIONS)
    {
        list += QStringLiteral(" and %1 more").arg(omissions.size() - MAX_NAMED_OMISSIONS);
    }
    return QStringLiteral("Engine Raster plays %1 without %2. The game leaves them out; the World keeps them.")
        .arg(worldName, list);
}

// NOLINTBEGIN(bugprone-easily-swappable-parameters): named project paths and renderer, matching the header.
bool PreparePlayableWorld(const QString& root,
                          const QString& relativeWorld,
                          const WorldDocument& world,
                          const QString& renderer,
                          const QString& destination,
                          const cook::Cancellation* cancelOrNull,
                          QString& outError,
                          QStringList* warningsOrNull,
                          const QByteArray& cookedBehaviorPackage)
// NOLINTEND(bugprone-easily-swappable-parameters)
{
    if (relativeWorld.isEmpty() == true || QDir::isAbsolutePath(relativeWorld) == true ||
        relativeWorld != QDir::cleanPath(relativeWorld) || relativeWorld == ".."_L1 ||
        relativeWorld.startsWith("../"_L1) == true)
    {
        outError = QStringLiteral("Choose a World using its path relative to the project root.");
        return false;
    }
    if (world.HasBuiltInSchema() == false ||
        renderer != QString::fromLatin1(content::scene_format::PLAYABLE_RASTER_RENDERER.data()))
    {
        outError = QStringLiteral("%1: choose a built-in World and the raster renderer for Play.").arg(relativeWorld);
        return false;
    }
    QJsonArray entities;
    QJsonArray warnings;
    QJsonValue climate;
    QJsonObject behaviorPackage;
    bool hasSwitches = false;
    uint32 manifestVersion = 0;
    RenderScene authored;
    WorldDocument drawn = world;
    WorldPlayVoxels voxels;
    if (CheckCancellation(cancelOrNull, outError) == false ||
        EncodeClimate(world, relativeWorld, climate, outError) == false ||
        ExtractEntities(world, entities, warnings, manifestVersion, outError) == false ||
        EncodeWorldPlaySwitches(world, entities, hasSwitches, outError) == false ||
        EncodeWorldPlayBehaviors(world, cookedBehaviorPackage, entities, behaviorPackage, outError) == false ||
        RemoveGeneratedHumans(drawn, outError) == false ||
        RenderScene::Load(root, drawn, authored, outError, false) == false ||
        EncodeWorldPlayVoxels(root, relativeWorld, world, authored, voxels, outError) == false)
    {
        return false;
    }
    if (authored.AtmosphereStatus.isEmpty() == false)
    {
        QStringList owners;
        for (const QJsonValue entity : FindWorldAtmosphereEntities(world.Draft()))
        {
            owners.append(world.GetEntityKey(entity.toObject()));
        }
        outError = owners.join(QStringLiteral(", ")) + QStringLiteral(" / Atmosphere: ") + authored.AtmosphereStatus;
        return false;
    }
    const graphics::renderer::AtmosphereDescription sky = authored.GetAtmosphereForView();
    QJsonObject level = world.SceneLevel();
    cook::EditorSceneResult assembly;
    if (level.isEmpty() == false && AssembleImports(root, level, cancelOrNull, assembly, outError) == false)
    {
        return false;
    }
    const QJsonObject response =
        QJsonDocument::fromJson(QByteArray::fromRawData(reinterpret_cast<const char*>(assembly.Response.GetData()),
                                                        static_cast<qsizetype>(assembly.Response.GetSize())))
            .object();
    const QJsonObject artifacts = response.value("artifacts"_L1).toObject();
    for (const QJsonValue warning : response.value("warnings"_L1).toArray())
    {
        warnings.append(warning);
    }
    const QString id = world.HasUuidRecords() == true ? world.Draft().value("document"_L1).toString()
                                                      : level.value("id"_L1).toString(relativeWorld);
    if (level.isEmpty() == true)
    {
        level.insert("id"_L1, id);
        level.insert("camera"_L1, MakeStartViewJson({ .EyeWorld = {0, 0, 1}, .TargetWorld = {}, .VerticalFov = 1 }));
    }
    const QByteArray imported = QByteArray::fromRawData(reinterpret_cast<const char*>(assembly.Scene.GetData()),
                                                        static_cast<qsizetype>(assembly.Scene.GetSize()));
    RenderScene composed;
    QByteArray bundle;
    if (CheckCancellation(cancelOrNull, outError) == false ||
        RenderScene::Merge(authored, imported, level, composed, outError, artifacts, &bundle) == false)
    {
        return false;
    }
    QHash<QString, QString> objectOwners;
    for (const QJsonValue entry : world.Draft().value("entities"_L1).toArray())
    {
        const QJsonObject entity = entry.toObject();
        const QString key = world.GetEntityKey(entity);
        objectOwners.insert(key, key);
        if (entity.value("components"_L1).toObject().contains(GetTerrainComponentId()) == true)
        {
            objectOwners.insert(GetTerrainWaterObjectId(key), key);
        }
    }
    namespace format = content::scene_format;
    const QString fluidComponent = QString::fromLatin1(format::PLAYABLE_FLUID_SURFACE.data());
    QHash<QString, QJsonObject> fluidSurfaces;
    for (const QJsonValue entry : world.Draft().value("entities"_L1).toArray())
    {
        const QJsonObject entity = entry.toObject();
        const QJsonValue settings = entity.value("components"_L1).toObject().value(fluidComponent);
        if (settings.isObject() == true)
        {
            fluidSurfaces.insert(world.GetEntityKey(entity), settings.toObject());
        }
    }
    if (fluidSurfaces.size() > static_cast<qsizetype>(format::MAX_PLAYABLE_FLUID_SURFACES))
    {
        outError = QStringLiteral("%1: reduce the number of Fluid Surface components to %2.")
                       .arg(relativeWorld)
                       .arg(format::MAX_PLAYABLE_FLUID_SURFACES);
        return false;
    }
    const QString glowMember = QString::fromLatin1(format::PLAYABLE_GLOW_LIGHT.data());
    bool hasFixtureGlow = false;
    QSet<QString> matchedFluids;
    QJsonArray objects;
    QSet<QString> colliders = GetWorldStaticColliderEntityIds(world);
    // Play collides with the cells of these grids, so an edit moves the surface that blocks as well as the drawn one.
    colliders.subtract(voxels.Entities);
    for (qsizetype i = 0; i < composed.Objects.size(); ++i)
    {
        const PreviewObject& object = composed.Objects[i];
        const QString owner = objectOwners.value(object.Id);
        if (owner.isEmpty() == true)
        {
            outError = QStringLiteral("%1: assign the render object %2 to a World entity before preparing Play.")
                           .arg(relativeWorld, object.Id);
            return false;
        }
        const uint64 sourceId = composed.Definition->Objects[static_cast<usize>(i)].SourceId;
        const bool isCollider = colliders.remove(object.Id) == true;
        QJsonObject record{{"entity"_L1, owner},
                           {"sourceId"_L1, QString::number(sourceId)},
                           {"staticCollider"_L1, isCollider}};
        if (composed.FixtureGlowLights.contains(object.Id) == true)
        {
            record.insert(glowMember, QString::number(composed.FixtureGlowLights.value(object.Id)));
            hasFixtureGlow = true;
        }
        if (fluidSurfaces.contains(owner) == true)
        {
            const QJsonObject settings = fluidSurfaces.value(owner);
            if (matchedFluids.contains(owner) == true || isCollider == true)
            {
                outError = QStringLiteral("%1: attach Fluid Surface to one visible plane and remove Static Collider.")
                               .arg(owner);
                return false;
            }
            if (IsPlayableFluidPlane(GetRenderSceneMeshPositions(composed, object.Mesh)) == false)
            {
                outError = QStringLiteral("%1: choose a flat rectangular XZ mesh at least %2 m wide and long.")
                               .arg(owner)
                               .arg(static_cast<float64>(format::MIN_PLAYABLE_FLUID_PLANE_SPAN));
                return false;
            }
            const float64 depth = settings.value("restingDepth"_L1).toDouble(format::DEFAULT_PLAYABLE_FLUID_DEPTH);
            const float64 ripple =
                settings.value("initialRipple"_L1).toDouble(format::DEFAULT_PLAYABLE_FLUID_RIPPLE_METRES);
            if (ripple > depth * format::MAX_PLAYABLE_FLUID_INITIAL_WAVE)
            {
                outError = QStringLiteral("%1: set Initial ripple to at most one quarter of Resting depth.").arg(owner);
                return false;
            }
            const float64 damping = settings.value("damping"_L1).toDouble(format::DEFAULT_PLAYABLE_FLUID_DAMPING);
            QJsonObject fluid{{"restingDepth"_L1, depth}, {"initialRipple"_L1, ripple}, {"damping"_L1, damping}};
            const QString waterProperty = QString::fromLatin1(format::PLAYABLE_FLUID_PROCEDURAL_WATER);
            if (settings.value(waterProperty).toBool() == true)
            {
                // Thanks to Stephen McAuley, "The Challenges of Rendering an Open World in Far Cry 5",
                // SIGGRAPH 2018, slides 18–37 (https://advances.realtimerendering.com/s2018/).
                // Check water and atmosphere together. Only Edit allows the opaque fallback on this profile.
                if (sky.IsEnabled == true)
                {
                    outError = QStringLiteral("%1 (%2): Engine Raster cannot draw Procedural Water with Atmosphere. "
                                              "Turn off Procedural Water on the Fluid Surface to keep the simulation "
                                              "and sky, then save the World and retry.")
                                   .arg(world.Entity(owner).value("name"_L1).toString(), owner);
                    return false;
                }
                fluid.insert(waterProperty, true);
                manifestVersion = format::PLAYABLE_WORLD_PROCEDURAL_WATER_VERSION;
            }
            else if (manifestVersion < format::PLAYABLE_WORLD_FLUID_SURFACE_VERSION)
            {
                manifestVersion = format::PLAYABLE_WORLD_FLUID_SURFACE_VERSION;
            }
            record.insert(fluidComponent, fluid);
            matchedFluids.insert(owner);
        }
        objects.append(record);
        if (composed.Surfaces[object.Surface].HasUnresolvedMaterial == true)
        {
            outError = QStringLiteral("%1: map the unresolved material before preparing Play.").arg(object.Id);
            return false;
        }
    }
    for (const QString& owner : fluidSurfaces.keys())
    {
        if (matchedFluids.contains(owner) == false)
        {
            outError =
                QStringLiteral("%1: attach Fluid Surface to a visible Plane or a flat rectangular mesh.").arg(owner);
            return false;
        }
    }
    if (colliders.isEmpty() == false)
    {
        outError = QStringLiteral("%1: attach Static Collider to a visible mesh or remove the component.")
                       .arg(*colliders.cbegin());
        return false;
    }
    if (EncodeWorldPlaySequences(root, relativeWorld, world, composed, entities, outError) == false)
    {
        return false;
    }
    QJsonArray dependencies;
    for (QJsonObject::const_iterator entry = artifacts.constBegin(); entry != artifacts.constEnd(); ++entry)
    {
        dependencies.append(QJsonObject{{"id"_L1, entry.key()}, {"key"_L1, entry.value()}});
    }
    if (hasSwitches == true)
    {
        manifestVersion = format::PLAYABLE_WORLD_SWITCH_VERSION;
    }
    if (behaviorPackage.isEmpty() == false && manifestVersion == content::scene_format::PLAYABLE_WORLD_VERSION)
    {
        manifestVersion = content::scene_format::PLAYABLE_WORLD_BEHAVIOR_VERSION;
    }
    QByteArray lighting;
    const bool shouldShipLighting = world.Draft().value(QLatin1StringView(format::WORLD_COOKED_LIGHTING)).toBool();
    const bool hasVoxels = voxels.Grids.isEmpty() == false;
    if (shouldShipLighting == true && hasVoxels == true)
    {
        warnings.append(QStringLiteral("Using realtime lighting. Cooked lighting cannot follow a Voxel Grid that Play "
                                       "can edit. To ship it, remove Static Collider from the World's Voxel Grids."));
    }
    else if (shouldShipLighting == true)
    {
        lighting = EncodeCookedWorldLighting(QDir(root).filePath(relativeWorld), composed);
        if (lighting.isEmpty() == false && hasSwitches == false)
        {
            manifestVersion = format::PLAYABLE_WORLD_BAKED_LIGHTING_VERSION;
        }
        if (lighting.isEmpty() == true)
        {
            warnings.append(QStringLiteral("Using realtime lighting. Open the saved World in native Lit, wait for "
                                           "the current centroid bake, and save the World again before preparation."));
        }
    }
    QJsonObject observer = GetWorldEarthObserver(world.Draft());
    if (observer.value(WORLD_DAY_NIGHT_CYCLE).toBool() == true)
    {
        if (EncodeDayNight(authored, observer, outError) == false)
        {
            return false;
        }
        if (hasSwitches == false)
        {
            manifestVersion = format::PLAYABLE_WORLD_DAY_NIGHT_VERSION;
        }
    }
    QJsonObject manifest{
        {"version"_L1, static_cast<int32>(manifestVersion)},
        {"world"_L1, id},
        {"source"_L1, relativeWorld},
        {"worldSha256"_L1, ComputeDigest(world.Encode())},
        {"sceneSha256"_L1,
         bundle.isEmpty() == true ? ComputeDigest(bundle) : QString::fromLatin1(composed.PacketIdentity.toHex())},
        {"renderer"_L1, renderer},
        {"entities"_L1, entities},
        {"objects"_L1, objects},
        {"earthObserver"_L1, observer},
        {"atmosphere"_L1, EncodeAtmosphere(sky)},
        {"climate"_L1, climate},
        {"artifacts"_L1, dependencies},
        {"warnings"_L1, warnings}};
    if (behaviorPackage.isEmpty() == false)
    {
        manifest.insert("behaviorPackage"_L1, behaviorPackage);
    }
    if (lighting.isEmpty() == false)
    {
        manifest.insert("sceneBytes"_L1, bundle.size());
        if (behaviorPackage.isEmpty() == true)
        {
            manifest.insert("behaviorPackage"_L1, QJsonValue::Null);
        }
    }
    if (destination.endsWith(".luplay"_L1) == false)
    {
        outError = QStringLiteral("Choose a .luplay output file.");
        return false;
    }
    QJsonValue weatherStart;
    QJsonObject zones;
    QStringList zoneWarnings;
    if (EncodeWeatherStart(world, relativeWorld, weatherStart, outError) == false ||
        CheckCancellation(cancelOrNull, outError) == false ||
        StageWorldAmbienceZones(root, destination, world.Draft(), zones, zoneWarnings, outError) == false)
    {
        return false;
    }
    if (zoneWarnings.isEmpty() == false)
    {
        for (const QString& warning : zoneWarnings)
        {
            warnings.append(warning);
        }
        manifest.insert("warnings"_L1, warnings);
    }
    const bool hasAmbience = world.Draft().contains("ambience"_L1);
    const bool hasWeatherStart = weatherStart.isUndefined() == false;
    const bool hasZones = zones.isEmpty() == false;
    // Each version holds the members of the one before it, null when this World does not use them.
    if (hasAmbience == true || hasWeatherStart == true || hasZones == true)
    {
        QJsonValue ambience(QJsonValue::Null);
        if (hasAmbience == true)
        {
            QJsonObject binding = world.Draft().value("ambience"_L1).toObject();
            if (StageWorldAmbience(root, destination, binding, outError) == false)
            {
                return false;
            }
            ambience = binding;
        }
        manifest.insert("version"_L1, static_cast<int32>(format::PLAYABLE_WORLD_AMBIENCE_VERSION));
        manifest.insert("ambience"_L1, ambience);
        const bool isSessionScoped = ambience.toObject().contains("scope"_L1);
        if (hasWeatherStart == true || hasZones == true || isSessionScoped == true)
        {
            manifest.insert("version"_L1, static_cast<int32>(format::PLAYABLE_WORLD_WEATHER_START_VERSION));
            manifest.insert("weatherStart"_L1, hasWeatherStart == true ? weatherStart : QJsonValue(QJsonValue::Null));
        }
        if (hasZones == true || isSessionScoped == true)
        {
            const uint32 version = isSessionScoped == true ? format::PLAYABLE_WORLD_SESSION_AMBIENCE_VERSION
                                                           : format::PLAYABLE_WORLD_AMBIENCE_ZONES_VERSION;
            manifest.insert("version"_L1, static_cast<int32>(version));
            manifest.insert("ambienceZones"_L1, hasZones == true ? QJsonValue(zones) : QJsonValue(QJsonValue::Null));
        }
        if (lighting.isEmpty() == true)
        {
            manifest.insert("sceneBytes"_L1, QJsonValue::Null);
        }
        if (behaviorPackage.isEmpty() == true)
        {
            manifest.insert("behaviorPackage"_L1, QJsonValue::Null);
        }
    }
    if (hasVoxels == true)
    {
        for (const QLatin1StringView member :
             {"ambience"_L1, "weatherStart"_L1, "ambienceZones"_L1, "behaviorPackage"_L1})
        {
            if (manifest.contains(member) == false)
            {
                manifest.insert(member, QJsonValue::Null);
            }
        }
        manifest.insert("version"_L1, static_cast<int32>(format::PLAYABLE_WORLD_VOXEL_VERSION));
        manifest.insert("sceneBytes"_L1, bundle.size());
        manifest.insert("voxelGrids"_L1, voxels.Grids);
    }
    if (hasFixtureGlow == true)
    {
        for (const QLatin1StringView member : {"ambience"_L1,
                                               "weatherStart"_L1,
                                               "ambienceZones"_L1,
                                               "behaviorPackage"_L1,
                                               "sceneBytes"_L1,
                                               "voxelGrids"_L1})
        {
            if (manifest.contains(member) == false)
            {
                manifest.insert(member, QJsonValue::Null);
            }
        }
        manifest.insert("version"_L1, static_cast<int32>(format::PLAYABLE_WORLD_FIXTURE_GLOW_VERSION));
    }
    QByteArray header = QJsonDocument(manifest).toJson(QJsonDocument::Compact);
    SealCookedWorldLighting(header, lighting);
    header.append('\n');
    if (header.size() - 1 > static_cast<qsizetype>(content::scene_format::MAX_PLAYABLE_MANIFEST_BYTES))
    {
        outError = QStringLiteral("World manifest exceeds its byte budget. Split the World into smaller imports.");
        return false;
    }
    QSaveFile file(destination);
    if (file.open(QIODevice::WriteOnly) == false || file.write(header) != header.size() ||
        file.write(bundle) != bundle.size() || file.write(lighting) != lighting.size() ||
        file.write(voxels.Cells) != voxels.Cells.size())
    {
        outError = QStringLiteral("Choose a writable snapshot destination. %1").arg(file.errorString());
        return false;
    }
    if (CheckCancellation(cancelOrNull, outError) == false)
    {
        return false;
    }
    if (file.commit() == false)
    {
        outError = QStringLiteral("Choose a writable snapshot destination. %1").arg(file.errorString());
        return false;
    }
    if (warningsOrNull != nullptr)
    {
        warningsOrNull->clear();
        for (const QJsonValue warning : warnings)
        {
            warningsOrNull->append(warning.toString());
        }
    }
    outError.clear();
    return true;
}
namespace
{
bool LoadProjectWorldSchema(const QString& projectRoot, WorldDocument& outWorld, QString& outError)
{
    const QString schemaPath = QDir(projectRoot).filePath(QStringLiteral("authoring/world.schema.json"));
    const QFileInfo schemaFile(schemaPath);
    QByteArray schema;
    const bool hasSchema = schemaFile.exists() == true || schemaFile.isSymLink() == true;
    if ((hasSchema == true
             ? ProjectFiles::Read(projectRoot, schemaPath, WorldDocument::MAX_SCHEMA_BYTES, schema, outError)
             : ReadBuiltInWorldAsset(QStringLiteral("world.schema.json"), schema, outError)) == false ||
        outWorld.LoadSchema(schema, outError, projectRoot) == false)
    {
        return false;
    }
    return true;
}

bool ReadDraftWorldFile(const QString& draftPath, QByteArray& outBytes, QString& outError)
{
    const QFileInfo info(draftPath);
    if (info.isSymLink() == true || info.isFile() == false)
    {
        outError = QStringLiteral("The World draft snapshot is missing or is not a regular file.");
        return false;
    }
    QFile file(draftPath);
    if (file.open(QIODevice::ReadOnly) == false)
    {
        outError = QStringLiteral("Could not open the World draft snapshot: %1").arg(file.errorString());
        return false;
    }
    const QByteArray bytes = file.read(WorldDocument::MAX_BYTES + 1);
    if (file.error() != QFileDevice::NoError || bytes.size() > WorldDocument::MAX_BYTES || file.atEnd() == false)
    {
        outError = QStringLiteral("The World draft snapshot could not be read or exceeds the World byte limit.");
        return false;
    }
    outBytes = bytes;
    return true;
}
} // namespace

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
bool LoadSavedProjectWorld(const QString& root,
                           const QString& relativeWorld,
                           WorldDocument& outWorld,
                           QString& outError)
{
    // Resolve the root itself (for example macOS /var -> /private/var), so a project reached through a linked
    // parent folder reads; links inside the project are still refused by ProjectFiles::Read.
    const QString canonicalRoot = QFileInfo(root).canonicalFilePath();
    const QString projectRoot = canonicalRoot.isEmpty() == true ? root : canonicalRoot;
    const QString path = QDir(projectRoot).filePath(relativeWorld);
    QByteArray bytes;
    WorldDocument world;
    if (LoadProjectWorldSchema(projectRoot, world, outError) == false ||
        ProjectFiles::Read(projectRoot, path, WorldDocument::MAX_BYTES, bytes, outError) == false ||
        world.Load(bytes, outError) == false)
    {
        return false;
    }
    outWorld = foundation::Move(world);
    return true;
}
bool PrepareSavedPlayableWorld(const QString& root,
                               const QString& relativeWorld,
                               const QString& renderer,
                               const QString& destination,
                               QString& outError,
                               QStringList* warningsOrNull,
                               const QByteArray& cookedBehaviorPackage)
{
    WorldDocument world;
    if (LoadSavedProjectWorld(root, relativeWorld, world, outError) == false)
    {
        return false;
    }
    return PreparePlayableWorld(root,
                                relativeWorld,
                                world,
                                renderer,
                                destination,
                                nullptr,
                                outError,
                                warningsOrNull,
                                cookedBehaviorPackage);
}
bool PrepareDraftPlayableWorld(const QString& root,
                               const QString& relativeWorld,
                               const QString& draftPath,
                               const QString& renderer,
                               const QString& destination,
                               QString& outError,
                               QStringList* warningsOrNull,
                               const QByteArray& cookedBehaviorPackage)
{
    const QString canonicalRoot = QFileInfo(root).canonicalFilePath();
    const QString projectRoot = canonicalRoot.isEmpty() == true ? root : canonicalRoot;
    QByteArray bytes;
    WorldDocument world;
    if (LoadProjectWorldSchema(projectRoot, world, outError) == false ||
        ReadDraftWorldFile(draftPath, bytes, outError) == false || world.Load(bytes, outError) == false)
    {
        return false;
    }
    return PreparePlayableWorld(projectRoot,
                                relativeWorld,
                                world,
                                renderer,
                                destination,
                                nullptr,
                                outError,
                                warningsOrNull,
                                cookedBehaviorPackage);
}

namespace
{
/// Name of the resolved scattering model a cooked material carries, for the export manifest.
QString MaterialModelName(content::scene_format::MaterialModel model)
{
    switch (model)
    {
        case content::scene_format::MaterialModel::HairCard:
            return QStringLiteral("hair_card");
        case content::scene_format::MaterialModel::AnisotropicMetal:
            return QStringLiteral("anisotropic_metal");
        case content::scene_format::MaterialModel::Eye:
            return QStringLiteral("eye");
        case content::scene_format::MaterialModel::Skin:
            return QStringLiteral("skin");
        case content::scene_format::MaterialModel::MetallicRoughness:
            return QStringLiteral("metallic_roughness");
        case content::scene_format::MaterialModel::Diffuse:
            return QStringLiteral("diffuse");
        case content::scene_format::MaterialModel::ProjectBrdf:
            return QStringLiteral("project_brdf");
        case content::scene_format::MaterialModel::Program:
            return QStringLiteral("program");
        default:
            return QStringLiteral("other");
    }
}

/// Describe each imported material slot of a cooked definition: its name, resolved model, alpha mask
/// and whether it binds a texture, so a consumer can prove the hair opacity map and skin inputs survived.
QJsonArray DescribeMaterialSlots(const resources::SceneDefinition& scene)
{
    QJsonArray slots;
    for (const resources::SceneMaterial& material : scene.Materials)
    {
        const std::string_view name = material.Name.View();
        slots.append(QJsonObject{{"name"_L1, QString::fromUtf8(name.data(), static_cast<qsizetype>(name.size()))},
                                 {"model"_L1, MaterialModelName(material.Scattering.Model)},
                                 {"alphaMasked"_L1, material.IsAlphaMasked},
                                 {"alphaCutoff"_L1, static_cast<double>(material.AlphaCutoff)},
                                 {"hasTexture"_L1, material.Texture != ~uint32{0}}});
    }
    return slots;
}
} // namespace

bool ComposeCookedWorldScene(const QString& root,
                             const WorldDocument& world,
                             const QJsonObject* cameraOrNull,
                             const cook::Cancellation* cancelOrNull,
                             QByteArray& outBundle,
                             QJsonObject& outManifest,
                             QString& outError,
                             RenderScene* outSceneOrNull)
{
    RenderScene authored;
    if (RenderScene::Load(root, world, authored, outError, false) == false)
    {
        return false;
    }
    if (authored.AtmosphereStatus.isEmpty() == false)
    {
        outError = QStringLiteral("Resolve the World atmosphere before exporting its scene: %1")
                       .arg(authored.AtmosphereStatus);
        return false;
    }
    QJsonObject level = world.SceneLevel();
    const bool hasImports = level.isEmpty() == false;
    if (hasImports == false && cameraOrNull == nullptr)
    {
        outError = QStringLiteral("Import a scene into this World before exporting its cooked scene.");
        return false;
    }
    if (cameraOrNull != nullptr)
    {
        PreviewStartView view;
        if (TryParseStartView(*cameraOrNull, view) == false)
        {
            outError = QStringLiteral("Switch the viewport to Perspective and move the camera off its target before "
                                      "capturing the view.");
            return false;
        }
        if (hasImports == false)
        {
            // A World of authored entities only, as Play prepares it: the level carries just its identity and view.
            level.insert("id"_L1,
                         world.HasUuidRecords() == true ? world.Draft().value("document"_L1).toString()
                                                        : QStringLiteral("world"));
        }
        level.insert("camera"_L1, MakeStartViewJson(view));
    }
    cook::EditorSceneResult assembly;
    if (CheckCancellation(cancelOrNull, outError) == false ||
        (hasImports == true && AssembleImports(root, level, cancelOrNull, assembly, outError) == false) ||
        CheckCancellation(cancelOrNull, outError) == false)
    {
        return false;
    }
    const QJsonObject response =
        QJsonDocument::fromJson(QByteArray::fromRawData(reinterpret_cast<const char*>(assembly.Response.GetData()),
                                                        static_cast<qsizetype>(assembly.Response.GetSize())))
            .object();
    const QJsonObject artifacts = response.value("artifacts"_L1).toObject();
    const QByteArray imported = QByteArray::fromRawData(reinterpret_cast<const char*>(assembly.Scene.GetData()),
                                                        static_cast<qsizetype>(assembly.Scene.GetSize()));
    RenderScene composed;
    QByteArray bundle;
    if (RenderScene::Merge(authored, imported, level, composed, outError, artifacts, &bundle) == false)
    {
        return false;
    }
    if (bundle.isEmpty() == true || composed.Definition == nullptr)
    {
        outError = QStringLiteral("The cooked World scene is empty; import a scene with geometry.");
        return false;
    }
    for (const PreviewSurface& surface : composed.Surfaces)
    {
        if (surface.HasUnresolvedMaterial == true)
        {
            outError = QStringLiteral("Map every imported material before exporting the cooked scene.");
            return false;
        }
    }
    QJsonArray dependencies;
    for (QJsonObject::const_iterator entry = artifacts.constBegin(); entry != artifacts.constEnd(); ++entry)
    {
        dependencies.append(QJsonObject{{"id"_L1, entry.key()}, {"key"_L1, entry.value()}});
    }
    // The placement identities and transforms of each terrain, so a player can prove it mounted the same stands.
    QJsonArray foliage;
    for (const PreviewFoliageSet& set : composed.FoliageSets)
    {
        // Identities use all 64 bits, which a JSON number cannot hold.
        foliage.append(
            QJsonObject{{"sourceId"_L1, QString::number(set.SourceId)},
                        {"placements"_L1,
                         static_cast<int32>(CountWorldFoliagePlacements(set.Pages, set.DomainId, set.TerrainRevision))},
                        {"placementsSha256"_L1, ComputeWorldFoliageDigest(set.Pages)}});
    }
    outManifest = QJsonObject{{"version"_L1, 1},
                              {"worldSha256"_L1, ComputeDigest(world.Encode())},
                              {"sceneSha256"_L1, ComputeDigest(bundle)},
                              {"camera"_L1, level.value("camera"_L1)},
                              {"materialSlots"_L1, DescribeMaterialSlots(*composed.Definition)},
                              {"objects"_L1, static_cast<int>(composed.Definition->Objects.GetSize())},
                              {"meshes"_L1, static_cast<int>(composed.Definition->Meshes.GetSize())},
                              {"textures"_L1, static_cast<int>(composed.Definition->Textures.GetSize())},
                              {"lights"_L1, static_cast<int>(composed.Definition->Lights.GetSize())},
                              {"foliage"_L1, foliage},
                              {"artifacts"_L1, dependencies}};
    // Merge can return a view of the composed scene's storage; the caller's copy must own its bytes.
    outBundle = QByteArray(bundle.constData(), bundle.size());
    if (outSceneOrNull != nullptr)
    {
        *outSceneOrNull = foundation::Move(composed);
    }
    outError.clear();
    return true;
}

bool ExportCookedWorldScene(const QString& root,
                            const WorldDocument& world,
                            const QString& sceneDestination,
                            const QString& manifestDestination,
                            QString& outError,
                            RenderScene* outSceneOrNull)
{
    if (sceneDestination.endsWith(".luscn"_L1) == false || manifestDestination.endsWith(".json"_L1) == false)
    {
        outError = QStringLiteral("Choose a .luscn scene output and a .json manifest output.");
        return false;
    }
    QByteArray bundle;
    QJsonObject manifest;
    RenderScene composed;
    if (ComposeCookedWorldScene(root, world, nullptr, nullptr, bundle, manifest, outError, &composed) == false)
    {
        return false;
    }
    QSaveFile sceneFile(sceneDestination);
    if (sceneFile.open(QIODevice::WriteOnly) == false || sceneFile.write(bundle) != bundle.size() ||
        sceneFile.commit() == false)
    {
        outError = QStringLiteral("Choose a writable scene destination. %1").arg(sceneFile.errorString());
        return false;
    }
    const QByteArray manifestBytes = QJsonDocument(manifest).toJson(QJsonDocument::Indented);
    QSaveFile manifestFile(manifestDestination);
    if (manifestFile.open(QIODevice::WriteOnly) == false || manifestFile.write(manifestBytes) != manifestBytes.size() ||
        manifestFile.commit() == false)
    {
        outError = QStringLiteral("Choose a writable manifest destination. %1").arg(manifestFile.errorString());
        return false;
    }
    if (outSceneOrNull != nullptr)
    {
        *outSceneOrNull = foundation::Move(composed);
    }
    outError.clear();
    return true;
}
} // namespace ludus::editor
