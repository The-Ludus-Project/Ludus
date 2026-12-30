// Layered terrain in the live viewport, the project graph and player snapshots. tests/sdk_consumer/cliff_world/
// layers_trial.py runs it and times the snapshots. See docs/modules/graphics/terrain.md ("Measure layered terrain").
#include "entropy_fixture.h"
#include "internal/builtin_world.h"
#include "internal/graph_display_frames.h"
#include "internal/playable_world.h"
#include "internal/preview_shading.h"
#include "internal/preview_viewport.h"
#include "internal/render_graph_preview.h"
#include "internal/render_preview.h"
#include "internal/render_scene.h"
#include "internal/renderer_workspace.h"
#include "internal/world_document.h"
#include "internal/world_terrain.h"
#include "internal/world_terrain_layers.h"
#include "internal/world_terrain_materials.h"
#include "internal/world_terrain_sampled_heights.h"
#include "internal/world_terrain_stroke.h"
#include "terrain_trial_fixture.h"

#include <ludus/content/scene_format/terrain_layer_layout.h>
#include <ludus/foundation/base/core.h>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/graphics/rhi/gpu_scope.h>
#include <ludus/graphics/rhi/rhi.h>

#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QGuiApplication>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMap>
#include <QQuickWindow>
#include <QTest>
#include <QWindow>

#include <catch2/catch_test_macros.hpp>

namespace
{
using namespace ludus::editor;
using namespace ludus::foundation;
using namespace Qt::StringLiterals;
using tests::CaptureTerrain;
using tests::CreateTrialDevice;
using tests::WriteFile;
namespace rhi = ludus::graphics::rhi;

/// Faces the steep band across the middle and stays inside the smaller terrain.
constexpr PreviewStartView BAND_VIEW{ .EyeWorld = {-9, 9, 4}, .TargetWorld = {1, 3, 0}, .VerticalFov = 0.7F };
constexpr float64 SUN_INTENSITY = 10;
constexpr int32 PRESENT_TIMEOUT_MILLISECONDS = 60000;
constexpr uint64 PRESENTED_FRAMES = 4;

struct SweepView final
{
    const char* Name;
    PreviewStartView View;
};
/// Views of the painted patch edge, 6 m to 120 m away and along the ground.
constexpr SweepView SWEEP_VIEWS[] = {
    {"near", { .EyeWorld = {-9, 6, 5}, .TargetWorld = {-6, 0.5, 0}, .VerticalFov = 0.9F }},
    {"middle", { .EyeWorld = {-24, 20, 20}, .TargetWorld = {-6, 0.5, 0}, .VerticalFov = 0.7F }},
    {"far", { .EyeWorld = {-70, 60, 76}, .TargetWorld = {-6, 0.5, 0}, .VerticalFov = 0.5F }},
    {"grazing", { .EyeWorld = {-30, 3, 8}, .TargetWorld = {-6, 0.5, 0}, .VerticalFov = 0.5F }},
};

/// Bytes of an RGBA8 atlas with the levels that the material reads.
qint64 GetChainBytes(const QImage& image)
{
    qint64 bytes = 0;
    for (int32 level = 0; level <= LUDUS_TERRAIN_LAYER_MAX_LEVEL; ++level)
    {
        bytes += static_cast<qint64>(image.width() >> level) * (image.height() >> level) * 4;
    }
    return bytes;
}

/// The same steep band and undulation on any number of cells, one metre apart and centred at the origin.
QJsonObject MakeHeights(int32 cells)
{
    QJsonArray rows;
    for (int32 z = 0; z <= cells; ++z)
    {
        QJsonArray row;
        for (int32 x = 0; x <= cells; ++x)
        {
            const float64 positionX = x - cells * 0.5;
            const float64 positionZ = z - cells * 0.5;
            const float64 height =
                6 * math::SmoothStep01((positionX + 1.5) / 3) + 0.4 * math::Sin(positionZ * 0.5) + 0.5;
            row.append(math::Floor(height * 64 + 0.5) / 64);
        }
        rows.append(row);
    }
    return {{"spacingMetres"_L1, 1}, {"quantumMetres"_L1, 1.0 / 64}, {"cellsPerPage"_L1, 12}, {"rows"_L1, rows}};
}

struct TrialWorld final
{
    const char* Name;
    int32 Cells;
    /// Empty for the baked surface, otherwise the projection of every layer; "Default" keeps each layer's own.
    const char* Projection;
};

QJsonObject MakeRecipe(const WorldDocument& world, const TrialWorld& trial)
{
    QJsonObject recipe;
    for (const QJsonValue value : world.Component(GetTerrainComponentId()).value("properties"_L1).toArray())
    {
        const QJsonObject property = value.toObject();
        recipe.insert(property.value("id"_L1).toString(), property.value("default"_L1));
    }
    SetSampledTerrainSource(MakeHeights(trial.Cells), recipe);
    recipe.insert("surface"_L1, "Generated"_L1);
    recipe.insert(TERRAIN_RULES_FIELD,
                  QJsonDocument::fromJson(R"({"seed":7,"rules":[
        {"name":"Meadow","material":1,"weight":1},
        {"name":"Scree","material":2,"weight":1,"variation":0.8},
        {"name":"Cliff","material":3,"weight":6,"slope":[0.8,100,0.5]}]})")
                      .object());
    const QString projection = QString::fromLatin1(trial.Projection);
    if (projection.isEmpty() == false)
    {
        QJsonObject layers = MakeDefaultTerrainLayers();
        QJsonArray entries = layers.value("layers"_L1).toArray();
        for (qsizetype i = 0; i < entries.size() && projection != "Default"_L1; ++i)
        {
            QJsonObject entry = entries.at(i).toObject();
            entry.insert("projection"_L1, projection);
            entries.replace(i, entry);
        }
        layers.insert("layers"_L1, entries);
        recipe.insert(TERRAIN_LAYERS_FIELD, layers);
    }
    SetTerrainRecipeVersion(recipe);
    // Snow crosses the edge that two patches share at Z = 0.
    QString error;
    QJsonArray points;
    points.append(QJsonArray{-6, -4});
    points.append(QJsonArray{-6, 4});
    const bool hasPainted =
        AppendTerrainStroke(recipe, points, 2.5F, TerrainBrush::Paint, 1, error, terrain_palette::SNOW);
    INFO(error.toStdString());
    REQUIRE(hasPainted == true);
    return recipe;
}

QQuickWindow* FindGpuWindowOrNull()
{
    for (QWindow* window : QGuiApplication::allWindows())
    {
        if (window->objectName() == "LudusGpuViewport"_L1 && window->isVisible() == true)
        {
            return static_cast<QQuickWindow*>(window);
        }
    }
    return nullptr;
}

/// Profile the lit project graph. The built-in inspection views cap their longest edge at 1024 pixels.
void MeasureViewport(const RenderScene& scene, const QDir& directory, const QString& name)
{
    constexpr int32 WIDTH = 1280;
    constexpr int32 HEIGHT = 960;
    constexpr qsizetype WARMUP = 10;
    constexpr qsizetype SAMPLES = 100;
    RendererWorkspace workspace({});
    workspace.SetProject(directory.path(), 1);
    RenderPreview preview;
    PreviewViewport viewport(&preview);
    viewport.UseProjectGraph(workspace);
    workspace.SetPreviewSource(&preview);
    REQUIRE(workspace.PreviewRuntime() == true);
    RenderGraphPreview& graph = *workspace.GetPreviewOrNull();
    viewport.resize(QSize(WIDTH, HEIGHT) / viewport.devicePixelRatioF());
    viewport.show();
    viewport.raise();
    REQUIRE(QTest::qWaitForWindowExposed(&viewport) == true);
    REQUIRE(preview.SetScene(scene) == true);
    REQUIRE(preview.Start() == true);
    const bool hasFrame =
        QTest::qWaitFor([&]() { return graph.HasGpuFrame() == true && viewport.HasRetainedGraphFrame() == true; },
                        PRESENT_TIMEOUT_MILLISECONDS);
    INFO(graph.GetStatus().toStdString());
    REQUIRE(hasFrame == true);
    // Account for the toolbar and graph status after Qt has laid out the first frame.
    const QSize expected(WIDTH, HEIGHT);
    const QSize adjustment = (expected - viewport.GetDrawableSize()) / viewport.devicePixelRatioF();
    viewport.resize(viewport.size() + adjustment);
    const bool hasExtent = QTest::qWaitFor(
        [&]() { return graph.GetDisplayFrames().GetShownSize() == expected && viewport.GetDrawableSize() == expected; },
        PRESENT_TIMEOUT_MILLISECONDS);
    CAPTURE(viewport.GetDrawableSize().width(),
            viewport.GetDrawableSize().height(),
            graph.GetDisplayFrames().GetShownSize().width(),
            graph.GetDisplayFrames().GetShownSize().height());
    REQUIRE(hasExtent == true);

    // The probes can finish on different ticks. Only count pairs from the same submission.
    QMap<uint64, QJsonObject> pending;
    QJsonArray samples;
    const auto collect = [&](uint64 frame) {
        if (pending[frame].contains("frameNs"_L1) == true && pending[frame].contains("rasterNs"_L1) == true)
        {
            samples.append(pending.take(frame));
        }
    };
    const QMetaObject::Connection frames =
        QObject::connect(&preview,
                         &RenderPreview::GpuProfileSample,
                         &preview,
                         [&](uint64 frame, uint64, uint64, uint64 duration, bool isValid) {
                             pending[frame].insert("frameNs"_L1, isValid == true ? static_cast<qint64>(duration) : 0);
                             collect(frame);
                         });
    const QMetaObject::Connection passes = QObject::connect(
        &preview,
        &RenderPreview::GpuPassProfileBatch,
        &preview,
        [&](uint64 frame, uint64, uint64, const rhi::GpuPassTimings& batch) {
            QJsonArray raster;
            if (batch.State == rhi::GpuTimingState::Available && batch.DroppedPasses == 0)
            {
                for (usize i = 0; i < batch.Count; ++i)
                {
                    const rhi::GpuPassTiming& pass = batch.Passes[i];
                    if (pass.Kind == rhi::GpuPassKind::Raster)
                    {
                        raster.append(QJsonArray{
                            QString::fromUtf8(pass.Scope.Name.GetData()),
                            pass.Timing.State == rhi::GpuTimingState::Available ? pass.Timing.DurationNanoseconds : 0});
                    }
                }
            }
            pending[frame].insert("passCount"_L1, static_cast<qint64>(batch.Count));
            pending[frame].insert("rasterNs"_L1, raster);
            collect(frame);
        });
    // An unchanged raster view normally idles. Step it without changing the camera or scene revision.
    graph.SetPaused(true);
    REQUIRE(preview.SetGpuProfilingEnabled(true) == true);
    const bool hasSamples = QTest::qWaitFor(
        [&]() {
            if (graph.IsStepping() == false)
            {
                static_cast<void>(graph.Step());
            }
            preview.PollGpuProfiling();
            return samples.size() >= WARMUP + SAMPLES;
        },
        PRESENT_TIMEOUT_MILLISECONDS);
    QObject::disconnect(frames);
    QObject::disconnect(passes);
    static_cast<void>(preview.SetGpuProfilingEnabled(false));
    CAPTURE(samples.size(), pending.size());
    REQUIRE(hasSamples == true);
    REQUIRE(graph.GetDisplayFrames().GetShownSize() == QSize(WIDTH, HEIGHT));
    QJsonArray measured;
    for (qsizetype i = WARMUP; i < WARMUP + SAMPLES; ++i)
    {
        measured.append(samples.at(i));
    }
    const QJsonObject report{{"width"_L1, WIDTH}, {"height"_L1, HEIGHT}, {"samples"_L1, measured}};
    const QString base = directory.filePath(QStringLiteral("viewport-%1-project").arg(name));
    WriteFile(base + ".json"_L1, QJsonDocument(report).toJson());
    QQuickWindow* windowOrNull = FindGpuWindowOrNull();
    REQUIRE(windowOrNull != nullptr);
    REQUIRE(windowOrNull->grabWindow().save(base + ".png"_L1) == true);
    preview.Stop();
    workspace.SetPreviewSource(nullptr);
}

/// Present the scene in the live viewport and save what Qt Quick shows for each shading.
void CaptureViewport(const RenderScene& scene, const QDir& directory, const QString& name)
{
    RenderPreview preview;
    PreviewViewport viewport(&preview);
    viewport.resize(640, 480);
    viewport.show();
    REQUIRE(QTest::qWaitForWindowExposed(&viewport) == true);
    REQUIRE(preview.SetScene(scene) == true);
    REQUIRE(preview.Start() == true);
    for (const PreviewShading shading : {PreviewShading::Lit,
                                         PreviewShading::Albedo,
                                         PreviewShading::Normal,
                                         PreviewShading::Roughness,
                                         PreviewShading::Depth})
    {
        preview.SetShading(shading);
        QTest::qWait(50);
        const uint64 target = viewport.PresentedFrames() + PRESENTED_FRAMES;
        QElapsedTimer timer;
        timer.start();
        while (viewport.PresentedFrames() < target && preview.Running() == true &&
               timer.elapsed() < PRESENT_TIMEOUT_MILLISECONDS)
        {
            QTest::qWait(10);
        }
        INFO(preview.Status().toStdString());
        REQUIRE(viewport.PresentedFrames() >= target);
        QQuickWindow* windowOrNull = FindGpuWindowOrNull();
        REQUIRE(windowOrNull != nullptr);
        const QString file = QStringLiteral("viewport-%1-%2.png").arg(name, GetPreviewShadingKey(shading));
        REQUIRE(windowOrNull->grabWindow().save(directory.filePath(file)) == true);
    }
    preview.Stop();
}
} // namespace

TEST_CASE("Layered terrain in the live viewport, project graph and player snapshots", "[.terrain-layers-trial]")
{
    const QDir directory(qEnvironmentVariable("LUDUS_TERRAIN_LAYERS_TRIAL"));
    REQUIRE(directory.isAbsolute() == true);
    const QString root = directory.absolutePath();
    QByteArray schema;
    QString error;
    REQUIRE(ReadBuiltInWorldAsset(QStringLiteral("world.schema.json"), schema, error) == true);
    // Sampled heights stop at 64 samples per axis, and pages at four per axis, so the wide terrain has
    // 48 cells in pages of 12: four times the area.
    constexpr TrialWorld TRIALS[] = {
        {"baked", 24, ""},
        {"planar", 24, "Planar"},
        {"cliff", 24, "Cliff"},
        {"layers", 24, "Default"},
        {"layers-wide", 48, "Default"},
    };
    QJsonObject residency;
    for (const TrialWorld& trial : TRIALS)
    {
        const QString name = QString::fromLatin1(trial.Name);
        INFO(trial.Name);
        WorldDocument world;
        REQUIRE(world.LoadSchema(schema, error) == true);
        REQUIRE(world.New(error) == true);
        tests::SequentialEntropy state;
        const identity::EntropySource entropy = tests::MakeSequentialEntropySource(state);
        QString ground;
        QString sun;
        QString player;
        REQUIRE(EditWorldTerrain(world, entropy, {}, MakeRecipe(world, trial), ground, error) == true);
        REQUIRE(world.Attach(ground, error, GetStaticColliderComponentId()) == true);
        REQUIRE(CreateWorldObject(world, entropy, QStringLiteral("First Person Player"), player, error) == true);
        REQUIRE(CreateWorldObject(world, entropy, QStringLiteral("Directional Light"), sun, error) == true);
        QJsonObject components = world.Entity(player).value("components"_L1).toObject();
        QJsonObject transform = components.value("transform"_L1).toObject();
        transform.insert("x"_L1, -9);
        transform.insert("y"_L1, 7.4);
        transform.insert("z"_L1, 4);
        transform.insert("rx"_L1, -29);
        transform.insert("ry"_L1, -68);
        components.insert("transform"_L1, transform);
        REQUIRE(world.Edit(player, components, world.Entity(player).value("name"_L1).toString(), error) == true);
        // The default sun washes the ground out. This one keeps the lit colours in the middle of the range.
        components = world.Entity(sun).value("components"_L1).toObject();
        QJsonObject light = components.value("light"_L1).toObject();
        REQUIRE(light.contains("intensity"_L1) == true);
        light.insert("intensity"_L1, SUN_INTENSITY);
        components.insert("light"_L1, light);
        REQUIRE(world.Edit(sun, components, world.Entity(sun).value("name"_L1).toString(), error) == true);
        const QString relative = name + QStringLiteral(".world.json");
        WriteFile(directory.filePath(relative), world.Encode());
        WorldDocument saved;
        REQUIRE(LoadSavedProjectWorld(root, relative, saved, error) == true);
        REQUIRE(directory.mkdir(name) == true);
        const bool isPrepared = PrepareSavedPlayableWorld(root,
                                                          relative,
                                                          "raster"_L1,
                                                          directory.filePath(name + QStringLiteral("/world.luplay")),
                                                          error);
        INFO(error.toStdString());
        REQUIRE(isPrepared == true);
        WriteFile(directory.filePath(name + QStringLiteral("/spawn.txt")), player.toUtf8());
        RenderScene scene;
        const bool isLoaded = RenderScene::Load(root, saved, scene, error);
        INFO(error.toStdString());
        REQUIRE(isLoaded == true);
        CHECK(HasTerrainLayers(scene) == (trial.Projection[0] != '\0'));
        scene.StartView = BAND_VIEW;
        scene.HasStartView = true;
        rhi::Shutdown();
        rhi::DeviceHandle device;
        rhi::SurfaceHandle surface;
        CreateTrialDevice(device, surface);
        uint64 resourceBytes = 0;
        CaptureTerrain(scene,
                       BAND_VIEW,
                       directory.filePath(name + QStringLiteral("-graph.png")),
                       device,
                       surface,
                       &resourceBytes);
        rhi::Shutdown();
        QJsonObject resident{{"peakResourceBytes"_L1, static_cast<qint64>(resourceBytes)}};
        for (const PreviewSurface& layered : scene.Surfaces)
        {
            if (layered.TerrainControl < 0)
            {
                continue;
            }
            resident.insert("controlBytes"_L1,
                            static_cast<qint64>(scene.Textures[layered.TerrainControl].Pixels.sizeInBytes()));
            resident.insert("colorAtlasBytes"_L1, GetChainBytes(scene.Textures[layered.TerrainColorAtlas].Pixels));
            resident.insert("surfaceAtlasBytes"_L1, GetChainBytes(scene.Textures[layered.TerrainSurfaceAtlas].Pixels));
        }
        residency.insert(name, resident);
        const QString platform = QGuiApplication::platformName();
        if (platform == "cocoa"_L1)
        {
            MeasureViewport(scene, directory, name);
            rhi::Shutdown();
        }
        if (platform == "cocoa"_L1 || platform == "xcb"_L1 || platform.startsWith("wayland"_L1) == true)
        {
            CaptureViewport(scene, directory, name);
            // Near to far across the painted seam, then along the ground, with the light and exposure unchanged.
            for (const SweepView& sweep : SWEEP_VIEWS)
            {
                if (name == "layers-wide"_L1)
                {
                    scene.StartView = sweep.View;
                    CaptureViewport(scene, directory, name + QLatin1Char('-') + QLatin1StringView(sweep.Name));
                }
            }
        }
        rhi::Shutdown();
    }
    WriteFile(directory.filePath(QStringLiteral("residency.json")), QJsonDocument(residency).toJson());
}
