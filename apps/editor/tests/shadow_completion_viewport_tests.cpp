// A still World viewport and a raster capture must keep drawing until every raster shadow map of a World with many
// shadowed lights is drawn, and must then stop. LUDUS_SHADOW_COMPLETION_OUTPUT names a directory that receives the
// images.
#include "internal/builtin_world.h"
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
/// Long enough for several idle services of the preview, so a viewport that keeps drawing is noticed.
constexpr int32 IDLE_MILLISECONDS = 500;
constexpr int32 LIGHTS_PER_ROW = 8;
/// Half are point lights with up to six cube faces each, so the World needs more than the 64 faces one frame draws.
constexpr int32 LIGHT_COUNT = 48;
/// Small enough that the cube and its shadow fill much of the view that opening the World frames.
constexpr float64 FLOOR_METRES = 3;
constexpr float64 FLOOR_THICKNESS_METRES = 0.2;
constexpr float64 LIGHT_SPACING_METRES = 0.1;
constexpr float64 LIGHT_HEIGHT_METRES = 1.2;
constexpr float64 LIGHT_RANGE_METRES = 3;
constexpr float64 LIGHT_CANDELA = 0.05;
constexpr float64 DOWNWARD_DEGREES = -90;
/// Orbit of a newly opened World.
constexpr float32 OPENED_YAW_DEGREES = 25;
constexpr float32 OPENED_PITCH_DEGREES = 20;
constexpr float32 ORBIT_YAW_DEGREES = 50;
constexpr float32 ORBIT_PITCH_DEGREES = 35;
/// Display codes and share of pixels by which the live viewport may differ from a capture of the same camera: the
/// viewport draws reverse-Z and the capture conventional depth, so silhouettes may round differently.
constexpr int32 VIEWPORT_TOLERANCE_CODES = 2;
constexpr qsizetype VIEWPORT_DIFFERENCE_DIVISOR = 200;

/// Save a floor, a cube on it and a cluster of shadowed point and spot lights above the cube.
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
    for (int32 index = 0; index < LIGHT_COUNT; ++index)
    {
        const bool isSpot = index % 2 != 0;
        const QString id = "light-"_L1 + QString::number(index);
        QJsonObject entity = preset;
        entity.insert("id"_L1, id);
        entity.insert("name"_L1, id);
        QJsonObject components = entity.value("components"_L1).toObject();
        QJsonObject transform = components.value("transform"_L1).toObject();
        transform.insert("x"_L1, LIGHT_SPACING_METRES * (index % LIGHTS_PER_ROW));
        transform.insert("y"_L1, LIGHT_HEIGHT_METRES);
        transform.insert("z"_L1, LIGHT_SPACING_METRES * (index / LIGHTS_PER_ROW));
        transform.insert("rx"_L1, isSpot == true ? DOWNWARD_DEGREES : 0);
        components.insert("transform"_L1, transform);
        QJsonObject light = components.value("light"_L1).toObject();
        light.insert("kind"_L1, isSpot == true ? "spot"_L1 : "point"_L1);
        light.insert("intensity"_L1, LIGHT_CANDELA);
        light.insert("range"_L1, LIGHT_RANGE_METRES);
        light.insert("rasterShadows"_L1, true);
        components.insert("light"_L1, light);
        entity.insert("components"_L1, components);
        entities.append(entity);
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

TEST_CASE("A still World viewport and a raster capture draw every shadow map and then stop",
          "[editor][world-graph][shadow-completion]")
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
    const QString root = QDir(temporary.path()).canonicalPath();
    const QString path = QDir(root).filePath("shadows.world.json"_L1);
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
    REQUIRE(waitFor([&]() {
                return world.GetRenderPreview().Scene().AuthoredLights.Count == static_cast<uint32>(LIGHT_COUNT);
            }) == true);

    const QString output = qEnvironmentVariable("LUDUS_SHADOW_COMPLETION_OUTPUT");
    const auto save = [&](const QImage& image, QLatin1StringView name) {
        if (output.isEmpty() == false)
        {
            REQUIRE(image.save(QDir(output).filePath(name)) == true);
        }
    };
    uint64 shownRevision = 0;
    const auto settle = [&]() {
        const bool isDrawn = waitFor([&]() {
            return previewOrNull->GetPresentedRevision() > shownRevision && previewOrNull->HasPendingWork() == false &&
                   graphViewOrNull->GetImage().isNull() == false;
        });
        INFO(previewOrNull->GetStatus().toStdString());
        REQUIRE(isDrawn == true);
        shownRevision = previewOrNull->GetPresentedRevision();
        return graphViewOrNull->GetImage().convertToFormat(QImage::Format_RGBA8888);
    };

    // Opened and left still: the viewport finishes its shadow maps by itself.
    const QImage still = settle();
    save(still, "still-viewport.png"_L1);
    CHECK(previewOrNull->GetActivePackagePath() == GetDefaultRenderGraphRuntime());
    CHECK(previewOrNull->HasPendingShadowMaps() == false);

    // A finished still viewport submits nothing more.
    const QSignalSpy submissions(previewOrNull, &RenderGraphPreview::PreparingSubmission);
    QElapsedTimer idle;
    idle.start();
    while (idle.elapsed() < IDLE_MILLISECONDS)
    {
        QTest::qWait(1);
        graphs.ServicePreview();
    }
    CHECK(submissions.count() == 0);
    CHECK(previewOrNull->GetPresentedRevision() == shownRevision);

    // The capture's own maps take several frames, which it draws before it completes.
    renderer::ViewDescription view;
    REQUIRE(previewOrNull->TryGetPresentedView(view) == true);
    ViewportRasterCapture capture;
    ViewportRasterSource source;
    source.PackagePath = GetDefaultRenderGraphRuntime();
    source.ShouldKeepAntialiasing = true;
    QSize extent;
    QString error;
    const RenderPreview& viewport = world.GetRenderPreview();
    const bool isLoaded =
        capture.Load(viewport.GetDevice(), viewport.GetSurface(), source, still.size(), extent, error);
    INFO(error.toStdString());
    REQUIRE(isLoaded == true);
    REQUIRE(extent == still.size());
    REQUIRE(capture.Begin(viewport.Scene(), view, error) == true);
    QElapsedTimer timer;
    timer.start();
    while (capture.Service() == ViewportRasterPhase::Rendering && timer.elapsed() < WAIT_MILLISECONDS)
    {
        QTest::qWait(1);
    }
    INFO(capture.GetError().toStdString());
    REQUIRE(capture.GetPhase() == ViewportRasterPhase::Complete);
    CHECK(capture.GetFrameCount() > 1);
    CHECK(capture.WasStillAccumulating() == false);
    const QImage captured = capture.GetImage().convertToFormat(QImage::Format_RGBA8888);
    save(captured, "capture.png"_L1);
    const qsizetype pixels = static_cast<qsizetype>(still.width()) * still.height();
    const qsizetype tolerated = pixels / VIEWPORT_DIFFERENCE_DIVISOR;
    const qsizetype captureDifferences = CountDifferences(still, captured, VIEWPORT_TOLERANCE_CODES);
    CHECK(captureDifferences <= tolerated);

    // Camera moves submit further frames of the same maps. Returning to the first camera must show nothing new.
    const float32 openedZoom = viewport.GetOrbitDistance() / viewport.Scene().Radius;
    world.GetRenderPreview().Navigate(-1, {ORBIT_YAW_DEGREES, ORBIT_PITCH_DEGREES}, openedZoom, false);
    CHECK(CountDifferences(still, settle(), VIEWPORT_TOLERANCE_CODES) > tolerated);
    world.GetRenderPreview().Navigate(-1, {OPENED_YAW_DEGREES, OPENED_PITCH_DEGREES}, openedZoom, false);
    const QImage returned = settle();
    save(returned, "returned-viewport.png"_L1);
    const qsizetype returnDifferences = CountDifferences(still, returned, VIEWPORT_TOLERANCE_CODES);
    CHECK(returnDifferences <= tolerated);
    world.StopPreview();
    graphs.SetPreviewSource(nullptr);
}
