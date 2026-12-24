// Matched Lagazuoi DEM and winter atlas from Dolomites-Survival. See docs/modules/content/terrain.md
// for source revision, TINITALY attribution, trial instructions and cameras.
#include "entropy_fixture.h"
#include "internal/builtin_world.h"
#include "internal/playable_world.h"
#include "internal/render_graph_defaults.h"
#include "internal/render_scene.h"
#include "internal/viewport_raster_capture.h"
#include "internal/world_document.h"
#include "internal/world_terrain.h"
#include "internal/world_terrain_materials.h"
#include "internal/world_terrain_sampled_heights.h"

#include <ludus/foundation/base/core.h>
#include <ludus/graphics/renderer/render_graph.hpp>
#include <ludus/graphics/renderer/renderer.hpp>
#include <ludus/graphics/rhi/rhi.h>

#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QThread>
#include <catch2/catch_test_macros.hpp>

namespace
{
using namespace ludus::editor;
using namespace ludus::foundation;
using namespace Qt::StringLiterals;
namespace rhi = ludus::graphics::rhi;

void WriteFile(const QString& path, const QByteArray& bytes)
{
    QFile file(path);
    REQUIRE(file.open(QIODevice::WriteOnly | QIODevice::NewOnly) == true);
    REQUIRE(file.write(bytes) == bytes.size());
}

void CaptureTerrain(RenderScene& inoutScene, const QString& path, rhi::DeviceHandle device, rhi::SurfaceHandle surface)
{
    ViewportRasterSource source;
    source.PackagePath = GetDefaultRenderGraphRuntime();
    ViewportRasterCapture capture;
    QSize size;
    QString error;
    const bool isLoaded = capture.Load(device, surface, source, QSize(640, 480), size, error);
    INFO(error.toStdString());
    REQUIRE(isLoaded == true);
    ludus::graphics::renderer::ViewDescription view;
    inoutScene.StartView = { .EyeWorld = {230, 275, 282}, .TargetWorld = {0, 8, 0}, .VerticalFov = 1 };
    inoutScene.HasStartView = true;
    REQUIRE(inoutScene.DescribeSavedView(static_cast<uint32>(size.width()),
                                         static_cast<uint32>(size.height()),
                                         true,
                                         view,
                                         error) == true);
    REQUIRE(capture.Begin(inoutScene, view, error) == true);
    QElapsedTimer timer;
    timer.start();
    while (capture.Service() == ViewportRasterPhase::Rendering && timer.elapsed() < 60000)
    {
        QThread::usleep(250);
    }
    INFO(capture.GetError().toStdString());
    REQUIRE(capture.GetPhase() == ViewportRasterPhase::Complete);
    REQUIRE(capture.GetImage().save(path) == true);
}
} // namespace

TEST_CASE("Lagazuoi material rules and current baked colour in World and native Run", "[.terrain-material-trial]")
{
    const QDir directory(qEnvironmentVariable("LUDUS_TERRAIN_TRIAL"));
    REQUIRE(directory.isAbsolute() == true);
    const QString root = directory.absolutePath();
    QByteArray schema;
    QString error;
    REQUIRE(ReadBuiltInWorldAsset(QStringLiteral("world.schema.json"), schema, error) == true);
    WorldDocument world;
    REQUIRE(world.LoadSchema(schema, error) == true);
    REQUIRE(world.New(error) == true);
    QJsonObject recipe;
    for (const QJsonValue value : world.Component(GetTerrainComponentId()).value("properties"_L1).toArray())
    {
        const QJsonObject property = value.toObject();
        recipe.insert(property.value("id"_L1).toString(), property.value("default"_L1));
    }
    QJsonObject heights;
    REQUIRE(ImportSampledTerrainHeights(directory.filePath("dem.json"_L1), heights, error) == true);
    recipe.insert(TERRAIN_RULES_FIELD,
                  QJsonDocument::fromJson(R"({"seed":2717,"rules":[
        {"name":"Scree","material":2,"weight":1,"slope":[0,0.75,0.6],"variation":0.2},
        {"name":"Cliff","material":3,"weight":3,"slope":[1.1,100,0.65],"variation":0.15},
        {"name":"Crest","material":3,"weight":1,"curvature":[0.01,1,0.01]},
        {"name":"Snow","material":5,"weight":3,"altitude":[50,128,45],"slope":[0,0.45,0.5]},
        {"name":"Lee","material":5,"weight":2,"facingDegrees":340,"aspect":[0,65,40],"slope":[0,0.5,0.5]},
        {"name":"Grass","material":1,"weight":2,"altitude":[-128,-40,30],"slope":[0,0.4,0.4]}
    ]})")
                      .object());
    SetSampledTerrainSource(heights, recipe);
    tests::SequentialEntropy state;
    const identity::EntropySource entropy = tests::MakeSequentialEntropySource(state);
    QString ground;
    QString sun;
    QString player;
    REQUIRE(EditWorldTerrain(world, entropy, {}, recipe, ground, error) == true);
    REQUIRE(CreateWorldObject(world, entropy, QStringLiteral("First Person Player"), player, error) == true);
    REQUIRE(CreateWorldObject(world, entropy, QStringLiteral("Directional Light"), sun, error) == true);
    QJsonObject components = world.Entity(sun).value("components"_L1).toObject();
    QJsonObject light = components.value("light"_L1).toObject();
    light.insert("intensity"_L1, 4);
    components.insert("light"_L1, light);
    REQUIRE(world.Edit(sun, components, world.Entity(sun).value("name"_L1).toString(), error) == true);
    components = world.Entity(player).value("components"_L1).toObject();
    QJsonObject transform = components.value("transform"_L1).toObject();
    transform.insert("x"_L1, 117);
    transform.insert("y"_L1, 110);
    transform.insert("z"_L1, 111);
    transform.insert("rx"_L1, -13);
    transform.insert("ry"_L1, 38);
    components.insert("transform"_L1, transform);
    REQUIRE(world.Edit(player, components, world.Entity(player).value("name"_L1).toString(), error) == true);
    const QString relative = QStringLiteral("lagazuoi.world.json");
    WriteFile(directory.filePath(relative), world.Encode());
    WorldDocument saved;
    REQUIRE(LoadSavedProjectWorld(root, relative, saved, error) == true);
    QElapsedTimer timer;
    timer.start();
    TerrainBuild build;
    constexpr int32 COOKS = 100;
    for (int32 i = 0; i < COOKS; ++i)
    {
        REQUIRE(BuildTerrain(recipe, build, error) == true);
    }
    const int64 elapsed = timer.nsecsElapsed();
    const QJsonObject metrics{{"meanNanoseconds"_L1, static_cast<qint64>(elapsed / COOKS)},
                              {"weightBytes"_L1,
                               static_cast<qint64>(build.Materials.Weights.size()) *
                                   static_cast<qint64>(sizeof(ludus::content::terrain::TerrainMaterialWeights))}};
    WriteFile(directory.filePath("metrics.json"_L1), QJsonDocument(metrics).toJson());
    REQUIRE(directory.mkdir("rules"_L1) == true);
    const QString snapshot = directory.filePath("rules/world.luplay"_L1);
    const bool isPrepared = PrepareSavedPlayableWorld(root, relative, "raster"_L1, snapshot, error);
    INFO(error.toStdString());
    REQUIRE(isPrepared == true);
    RenderScene authored;
    REQUIRE(RenderScene::Load(root, saved, authored, error, false) == true);
    REQUIRE(authored.Textures.size() == 1);
    REQUIRE(authored.Objects.size() == 1);
    PreviewMesh& terrainMesh = authored.Meshes[authored.Objects.first().Mesh];
    REQUIRE(terrainMesh.Uvs.size() == build.Mesh.Positions.size());
    const QJsonObject level{
        {"id"_L1, saved.Draft().value("document"_L1)},
        {"camera"_L1, MakeStartViewJson({ .EyeWorld = {0, 0, 1}, .TargetWorld = {0, 0, 0}, .VerticalFov = 1 })}};
    rhi::Shutdown();
    rhi::DeviceHandle device;
    rhi::SurfaceHandle surface;
    rhi::DeviceDescription description;
    description.Required.PortableRaster = true;
    description.Storage.ResourceBytes = ludus::graphics::renderer::RASTER_WORLD_RESOURCE_BYTES;
    description.Storage.HostBytes = ludus::graphics::renderer::RASTER_WORLD_HOST_BYTES;
    REQUIRE(rhi::CreateDevice({},
                              {
                                  .Width = 1,
                                  .Height = 1,
                              },
                              description,
                              device,
                              surface) == rhi::DeviceStatus::Ready);
    RenderScene scene;
    REQUIRE(RenderScene::Merge(authored, {}, level, scene, error, {}) == true);
    CaptureTerrain(scene, directory.filePath("editor-rules.png"_L1), device, surface);
    // Use the atlas's actual texel centres, including the two endpoints of each terrain axis.
    const QImage region(directory.filePath("atlas.png"_L1));
    REQUIRE(region.size() == QSize(1801, 1801));
    const QImage atlas = region.copy(888, 888, 25, 25);
    REQUIRE(atlas.size() == QSize(25, 25));
    authored.Textures[0].Pixels = atlas.convertToFormat(QImage::Format_RGBA8888);
    for (ludus::foundation::math::Vector2& uv : terrainMesh.Uvs)
    {
        uv = (uv * 24.0F + ludus::foundation::math::Vector2{0.5F, 0.5F}) * (1.0F / 25.0F);
    }
    QByteArray bundle;
    REQUIRE(RenderScene::Merge(authored, {}, level, scene, error, {}, &bundle) == true);
    CaptureTerrain(scene, directory.filePath("editor-baked.png"_L1), device, surface);
    rhi::Shutdown();
    // The control replaces only the base texture and its UV mapping in the cooked scene.
    QFile header(snapshot);
    REQUIRE(header.open(QIODevice::ReadOnly) == true);
    QJsonObject manifest = QJsonDocument::fromJson(header.readLine()).object();
    manifest.insert("sceneSha256"_L1, QString::fromLatin1(scene.PacketIdentity.toHex()));
    REQUIRE(directory.mkdir("baked"_L1) == true);
    WriteFile(directory.filePath("baked/world.luplay"_L1),
              QJsonDocument(manifest).toJson(QJsonDocument::Compact) + '\n' + bundle);
}
