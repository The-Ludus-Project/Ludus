// A saved World with more point and spot lights in one place than a cluster cell lists must draw in the World
// viewport's default Raster graph as it does with full-list shading, before and after a light edit and a camera move.
// LUDUS_LIGHT_OVERFLOW_OUTPUT names an empty directory that receives the saved World, a Raster graph authored in the
// editor, the prepared Play package and the images; tests/sdk_consumer/light_overflow draws them with the installed
// SDK.
#include "internal/builtin_world.h"
#include "internal/playable_world.h"
#include "internal/render_graph_defaults.h"
#include "internal/render_graph_preview.h"
#include "internal/render_preview.h"
#include "internal/renderer_workspace.h"
#include "internal/viewport_device_description.h"
#include "internal/viewport_raster_capture.h"
#include "internal/world_document.h"
#include "internal/world_graph_view.h"
#include "internal/world_workspace.h"

#include <ludus/foundation/base/types.h>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/graphics/renderer/light_selection.hpp>
#include <ludus/graphics/renderer/lighting.hpp>
#include <ludus/graphics/renderer/renderer.hpp>
#include <ludus/graphics/rhi/device.h>
#include <ludus/platform/entropy.h>

#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLineEdit>
#include <QPushButton>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QWidget>

#include <catch2/catch_test_macros.hpp>

namespace
{
using namespace ludus::editor;
using namespace ludus::foundation;
using namespace Qt::StringLiterals;
namespace renderer = ludus::graphics::renderer;
namespace rhi = ludus::graphics::rhi;

constexpr int32 WINDOW_WIDTH = 1000;
constexpr int32 WINDOW_HEIGHT = 700;
constexpr int32 WAIT_MILLISECONDS = 120'000;
constexpr int32 LIGHTS_PER_ROW = 8;
/// Lights over the centre of the floor, more than the 32 a cell lists.
constexpr int32 CROWDED_LIGHTS = 40;
/// Lights in one corner. They stay out of the crowded cells, so those cells hold part of the light list.
constexpr int32 DISTANT_LIGHTS = 8;
constexpr float64 FLOOR_METRES = 12;
constexpr float64 FLOOR_THICKNESS_METRES = 0.2;
constexpr float64 LIGHT_SPACING_METRES = 0.1;
constexpr float64 LIGHT_HEIGHT_METRES = 1.2;
constexpr float64 CROWDED_RANGE_METRES = 3;
constexpr float64 DISTANT_RANGE_METRES = 1.5;
constexpr float64 DISTANT_CORNER_METRES = 4.5;
constexpr float64 CROWDED_CANDELA = 0.05;
constexpr float64 DISTANT_CANDELA = 0.5;
constexpr float64 DOWNWARD_DEGREES = -90;
constexpr QLatin1StringView EDITED_LIGHT("crowded-7");
constexpr float32 EDITED_CANDELA = 2;
constexpr float32 ORBIT_YAW_DEGREES = 50;
constexpr float32 ORBIT_PITCH_DEGREES = 35;
/// Orbit distance in multiples of the scene's orbit radius; 1 or less can put the camera inside the cube.
constexpr float32 ORBIT_DISTANCE_SCALE = 3;
/// Display codes and share of pixels by which the live viewport may differ from a capture of the same camera.
constexpr int32 VIEWPORT_TOLERANCE_CODES = 2;
constexpr qsizetype VIEWPORT_DIFFERENCE_DIVISOR = 200;

QJsonObject
MakeLight(const QJsonObject& preset, const QString& id, math::Vector3d positionWorld, bool isSpot, bool isCrowded)
{
    QJsonObject entity = preset;
    entity.insert("id"_L1, id);
    entity.insert("name"_L1, id);
    QJsonObject components = entity.value("components"_L1).toObject();
    QJsonObject transform = components.value("transform"_L1).toObject();
    transform.insert("x"_L1, positionWorld.X);
    transform.insert("y"_L1, positionWorld.Y);
    transform.insert("z"_L1, positionWorld.Z);
    transform.insert("rx"_L1, isSpot == true ? DOWNWARD_DEGREES : 0);
    components.insert("transform"_L1, transform);
    QJsonObject light = components.value("light"_L1).toObject();
    light.insert("kind"_L1, isSpot == true ? "spot"_L1 : "point"_L1);
    light.insert("intensity"_L1, isCrowded == true ? CROWDED_CANDELA : DISTANT_CANDELA);
    light.insert("range"_L1, isCrowded == true ? CROWDED_RANGE_METRES : DISTANT_RANGE_METRES);
    // The renderer fills at most 64 shadow-map faces per submission and leaves the rest unshadowed until a later one.
    // These lights would need more, so a still viewport and a one-frame capture could hold different maps.
    light.insert("rasterShadows"_L1, false);
    components.insert("light"_L1, light);
    entity.insert("components"_L1, components);
    return entity;
}

/// Save a floor, a pillar and the lights as a World file, and add a First Person Player spawn for Play.
void WriteWorld(const QString& path)
{
    QByteArray schema;
    QString error;
    REQUIRE(ReadBuiltInWorldAsset("world.schema.json"_L1, schema, error) == true);
    WorldDocument world;
    REQUIRE(world.LoadSchema(schema, error) == true);
    REQUIRE(world.New(error) == true);
    const auto create = [&](const QString& preset) {
        QString id;
        const bool isCreated = CreateWorldObject(world, ludus::platform::GetSystemEntropySource(), preset, id, error);
        INFO(error.toStdString());
        REQUIRE(isCreated == true);
        return id;
    };
    const QString floor = create("Cube"_L1);
    static_cast<void>(create("Cube"_L1));
    const QString lamp = create("Point Light"_L1);
    static_cast<void>(create("First Person Player"_L1));
    QJsonObject draft = world.Draft();
    QJsonArray entities;
    QJsonObject preset;
    for (const QJsonValue value : draft.value("entities"_L1).toArray())
    {
        QJsonObject entity = value.toObject();
        const QString id = entity.value("id"_L1).toString();
        if (id == lamp)
        {
            preset = entity;
            continue;
        }
        if (id == floor)
        {
            QJsonObject components = entity.value("components"_L1).toObject();
            QJsonObject transform = components.value("transform"_L1).toObject();
            transform.insert("sx"_L1, FLOOR_METRES);
            transform.insert("sy"_L1, FLOOR_THICKNESS_METRES);
            transform.insert("sz"_L1, FLOOR_METRES);
            transform.insert("y"_L1, -FLOOR_THICKNESS_METRES);
            components.insert("transform"_L1, transform);
            entity.insert("components"_L1, components);
        }
        entities.append(entity);
    }
    REQUIRE(preset.isEmpty() == false);
    for (int32 index = 0; index < CROWDED_LIGHTS + DISTANT_LIGHTS; ++index)
    {
        const bool isCrowded = index < CROWDED_LIGHTS;
        const float64 corner = isCrowded == true ? 0 : DISTANT_CORNER_METRES;
        const int32 column = index % LIGHTS_PER_ROW;
        const int32 row = index / LIGHTS_PER_ROW;
        const math::Vector3d positionWorld{corner + LIGHT_SPACING_METRES * column,
                                           LIGHT_HEIGHT_METRES,
                                           corner + LIGHT_SPACING_METRES * row};
        const QString id = (isCrowded == true ? "crowded-"_L1 : "distant-"_L1) + QString::number(index);
        entities.append(MakeLight(preset, id, positionWorld, index % 2 != 0, isCrowded));
    }
    draft.insert("entities"_L1, entities);
    WorldDocument authored;
    REQUIRE(authored.LoadSchema(schema, error) == true);
    const bool isValid = authored.Load(QJsonDocument(draft).toJson(), error);
    INFO(error.toStdString());
    REQUIRE(isValid == true);
    QFile file(path);
    REQUIRE(file.open(QIODevice::WriteOnly) == true);
    const QByteArray bytes = authored.Encode();
    REQUIRE(file.write(bytes) == bytes.size());
}

/// Cells that overflow with part of the light list, in the grid the renderer builds around this World.
uint32 CountOverflowCells(const RenderScene& scene)
{
    constexpr float32 HALF_FLOOR = static_cast<float32>(FLOOR_METRES * 0.5);
    renderer::LightClusterDescription grid;
    grid.Bounds = {{-HALF_FLOOR, -1, -HALF_FLOOR}, {HALF_FLOOR, 2, HALF_FLOOR}};
    renderer::LightClusters clusters;
    REQUIRE(renderer::BuildLightClusters(grid, scene.AuthoredLights.Lights, scene.AuthoredLights.Count, clusters) ==
            rhi::RasterStatus::Ready);
    return clusters.OverflowCells;
}

/// Draw the World in the default Raster graph on the viewport's own device, at the camera and extent it presented.
QImage CaptureView(const RenderPreview& viewport,
                   const renderer::ViewDescription& presentedView,
                   const QSize& size,
                   bool shouldUseFullList)
{
    ViewportRasterCapture capture;
    ViewportRasterSource source;
    source.PackagePath = GetDefaultRenderGraphRuntime();
    source.ShouldKeepAntialiasing = true;
    QSize extent;
    QString error;
    const bool isLoaded = capture.Load(viewport.GetDevice(), viewport.GetSurface(), source, size, extent, error);
    INFO(error.toStdString());
    REQUIRE(isLoaded == true);
    REQUIRE(extent == size);
    renderer::ViewDescription view = presentedView;
    view.DirectLighting = shouldUseFullList;
    const bool hasStarted = capture.Begin(viewport.Scene(), view, error);
    INFO(error.toStdString());
    REQUIRE(hasStarted == true);
    QElapsedTimer timer;
    timer.start();
    while (capture.Service() == ViewportRasterPhase::Rendering && timer.elapsed() < WAIT_MILLISECONDS)
    {
        QTest::qWait(1);
    }
    INFO(capture.GetError().toStdString());
    REQUIRE(capture.GetPhase() == ViewportRasterPhase::Complete);
    return capture.GetImage().convertToFormat(QImage::Format_RGBA8888);
}

/// Pixels with a channel that differs by more than `tolerance` codes.
qsizetype CountDifferences(const QImage& first, const QImage& second, int32 tolerance)
{
    REQUIRE(first.isNull() == false);
    REQUIRE(first.size() == second.size());
    qsizetype count = 0;
    for (int32 y = 0; y < first.height(); ++y)
    {
        for (int32 x = 0; x < first.width(); ++x)
        {
            const QColor left = first.pixelColor(x, y);
            const QColor right = second.pixelColor(x, y);
            count += qAbs(left.red() - right.red()) > tolerance || qAbs(left.green() - right.green()) > tolerance ||
                             qAbs(left.blue() - right.blue()) > tolerance
                         ? 1
                         : 0;
        }
    }
    return count;
}
} // namespace

TEST_CASE("A saved World that overflows a light cell matches full-list shading through a light edit and a camera move",
          "[editor][world-graph][light-overflow]")
{
    rhi::Shutdown();
    {
        rhi::DeviceHandle device;
        rhi::SurfaceHandle surface;
        rhi::StartupInfo failure;
        const rhi::DeviceStatus started = rhi::CreateDevice({},
                                                            { .Width = 1, .Height = 1 },
                                                            MakeViewportDeviceDescription(),
                                                            device,
                                                            surface,
                                                            &failure);
        rhi::Shutdown();
        if (started != rhi::DeviceStatus::Ready)
        {
            REQUIRE(failure.Error == rhi::StartupError::AdapterUnavailable);
            SKIP("[capability-unavailable:portable-raster] No native raster adapter");
        }
    }
    QTemporaryDir temporary;
    REQUIRE(temporary.isValid() == true);
    const QString output = qEnvironmentVariable("LUDUS_LIGHT_OVERFLOW_OUTPUT");
    const QString root = QDir(output.isEmpty() == true ? temporary.path() : output).canonicalPath();
    REQUIRE(root.isEmpty() == false);
    const QString path = QDir(root).filePath("overflow.world.json"_L1);
    WriteWorld(path);

    RendererWorkspace graphs({QStringLiteral(LUDUS_TEST_PYTHON), {}, QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT)});
    WorldWorkspace world;
    world.UseProjectGraph(graphs);
    graphs.SetPreviewSource(&world.GetRenderPreview());
    QObject::connect(&world, &WorldWorkspace::RenderPreviewChanged, &graphs, [&]() {
        graphs.SetPreviewSource(&world.GetRenderPreview());
    });
    graphs.EnableWorldRendering();
    graphs.SetProject(root, 1);
    world.SetProject(root, 1);
    world.resize(WINDOW_WIDTH, WINDOW_HEIGHT);
    world.show();
    REQUIRE(world.Open(path) == true);
    const auto waitFor = [&](const auto& isReady) {
        QElapsedTimer timer;
        timer.start();
        while (isReady() == false && timer.elapsed() < WAIT_MILLISECONDS)
        {
            QTest::qWait(1);
            graphs.ServicePreview();
        }
        return isReady();
    };
    REQUIRE(waitFor([&]() { return world.CanSave() == true; }) == true);
    world.ResumePreview();
    QWidget* viewportOrNull = world.findChild<QWidget*>("worldViewport"_L1);
    REQUIRE(viewportOrNull != nullptr);
    WorldGraphView* graphViewOrNull = viewportOrNull->findChild<WorldGraphView*>();
    REQUIRE(graphViewOrNull != nullptr);
    RenderGraphPreview* previewOrNull = graphs.GetPreviewOrNull();
    REQUIRE(previewOrNull != nullptr);
    const auto hasLight = [&](float32 candela) {
        const renderer::LightSelection& lights = world.GetRenderPreview().Scene().AuthoredLights;
        for (usize index = 0; index < lights.Count; ++index)
        {
            if (lights.Lights[index].Intensity == candela)
            {
                return true;
            }
        }
        return false;
    };

    // Compare the settled viewport, and an exact clustered/full-list pair at the camera it presented.
    uint64 shownRevision = 0;
    const auto compare = [&](const char* step) {
        INFO(step);
        const bool isDrawn = waitFor([&]() {
            return previewOrNull->GetPresentedRevision() > shownRevision && previewOrNull->HasPendingWork() == false &&
                   graphViewOrNull->GetImage().isNull() == false;
        });
        INFO(previewOrNull->GetStatus().toStdString());
        REQUIRE(isDrawn == true);
        CHECK(previewOrNull->GetActivePackagePath() == GetDefaultRenderGraphRuntime());
        shownRevision = previewOrNull->GetPresentedRevision();
        const QImage shown = graphViewOrNull->GetImage().convertToFormat(QImage::Format_RGBA8888);
        renderer::ViewDescription view;
        REQUIRE(previewOrNull->TryGetPresentedView(view) == true);
        const RenderPreview& viewport = world.GetRenderPreview();
        const QImage clustered = CaptureView(viewport, view, shown.size(), false);
        const QImage fullList = CaptureView(viewport, view, shown.size(), true);
        const qsizetype pixels = static_cast<qsizetype>(shown.width()) * shown.height();
        CHECK(CountDifferences(clustered, fullList, 1) == 0);
        // The viewport draws reverse-Z and the captures conventional depth, so silhouettes may round differently.
        CHECK(CountDifferences(shown, fullList, VIEWPORT_TOLERANCE_CODES) <= pixels / VIEWPORT_DIFFERENCE_DIVISOR);
        if (output.isEmpty() == false)
        {
            const QString name = QString::fromLatin1(step);
            REQUIRE(shown.save(QDir(root).filePath(name + "-viewport.png"_L1)) == true);
            REQUIRE(clustered.save(QDir(root).filePath(name + "-clustered.png"_L1)) == true);
            REQUIRE(fullList.save(QDir(root).filePath(name + "-full-list.png"_L1)) == true);
        }
        return clustered;
    };
    REQUIRE(waitFor([&]() { return hasLight(static_cast<float32>(CROWDED_CANDELA)); }) == true);
    const RenderScene& opened = world.GetRenderPreview().Scene();
    REQUIRE(opened.AuthoredLights.Count == static_cast<uint32>(CROWDED_LIGHTS + DISTANT_LIGHTS));
    const uint32 overflowCells = CountOverflowCells(opened);
    CHECK(overflowCells > 0);
    CHECK(overflowCells < sizeof(renderer::LightClusters::Counts));
    const QImage before = compare("opened");

    // Edit one of the crowded lights in Properties, then save the World.
    REQUIRE(world.SelectEntity(EDITED_LIGHT) == true);
    QLineEdit* intensityOrNull = world.findChild<QLineEdit*>("worldField:light/intensity"_L1);
    REQUIRE(intensityOrNull != nullptr);
    intensityOrNull->selectAll();
    QTest::keyClicks(intensityOrNull, "2"_L1);
    QPushButton* applyOrNull = world.findChild<QPushButton*>("worldApply"_L1);
    REQUIRE(applyOrNull != nullptr);
    REQUIRE(waitFor([&]() { return applyOrNull->isEnabled() == true; }) == true);
    applyOrNull->click();
    REQUIRE(waitFor([&]() { return hasLight(EDITED_CANDELA) == true && world.CanSave() == true; }) == true);
    REQUIRE(world.Save() == true);
    REQUIRE(waitFor([&]() { return world.Dirty() == false; }) == true);
    const QImage edited = compare("edited");
    CHECK(CountDifferences(before, edited, 1) > 0);

    // Orbit and move closer, staying outside the cube.
    const math::Vector2 orbitDegrees{ORBIT_YAW_DEGREES, ORBIT_PITCH_DEGREES};
    world.GetRenderPreview().Navigate(-1, orbitDegrees, ORBIT_DISTANCE_SCALE, false);
    CHECK(CountDifferences(edited, compare("moved"), 1) > 0);
    world.StopPreview();
    graphs.SetPreviewSource(nullptr);

    if (output.isEmpty() == false)
    {
        QSignalSpy finished(&graphs, &RendererWorkspace::JobFinished);
        REQUIRE(graphs.CreateGraph("Main"_L1, "raster"_L1) == true);
        REQUIRE(finished.wait(WAIT_MILLISECONDS) == true);
        INFO(graphs.GetStatusText().toStdString());
        REQUIRE(QFile::exists(QDir(root).filePath("graphs/Main/main.lushader.json"_L1)) == true);
        QString error;
        const bool isPrepared = PrepareSavedPlayableWorld(root,
                                                          "overflow.world.json"_L1,
                                                          "raster"_L1,
                                                          QDir(root).filePath("world.luplay"_L1),
                                                          error);
        INFO(error.toStdString());
        REQUIRE(isPrepared == true);
    }
}
