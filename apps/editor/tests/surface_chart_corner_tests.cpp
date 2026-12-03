#include "internal/builtin_world.h"
#include "internal/preview_lighting.h"
#include "internal/preview_viewport.h"
#include "internal/render_preview.h"
#include "internal/world_document.h"
#include "internal/world_surface_bake.h"

#include <ludus/content/scene_format/luscn.h>
#include <ludus/foundation/base/byte_order.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/graphics/renderer/tone_mapping.hpp>
#include <ludus/runtime/resources/scene.h>

#include <QDir>
#include <QFile>
#include <QFloat16>
#include <QGuiApplication>
#include <QImage>
#include <QQuickWindow>
#include <QSaveFile>
#include <QTemporaryDir>
#include <QTest>

#include <algorithm>
#include <bit>
#include <catch2/catch_test_macros.hpp>

namespace
{
using namespace ludus::editor;
using namespace ludus::foundation;
namespace rr = ludus::graphics::renderer;
constexpr int32 FRAME_DEADLINE_MS = 30000;
constexpr int32 WIDTH = 640;
constexpr int32 HEIGHT = 480;
constexpr float64 NANOSECONDS_PER_MILLISECOND = 1e6;

// Reproduce the two-plane room from the original #1692 capture through the
// actual World authoring loader, with untessellated built-in planes.
RenderScene LoadChartRoom(const QString& root, bool hasNearLight, const QString& worldPath = {})
{
    constexpr const char* ROOM = R"({
        "version": 1, "schema": "ludus.world.default.v1",
        "entities": [
          {"id":"floor","name":"Floor","components":{
            "transform":{"x":0,"y":0.25,"z":0,"rx":0,"ry":0,"rz":0,"sx":3,"sy":1,"sz":3},
            "renderable":{"mesh":"mesh.plane","texture":"","visible":true,"r":0.6,"g":0.6,"b":0.6}}},
          {"id":"wall","name":"Wall","components":{
            "transform":{"x":0,"y":1.75,"z":-1.5,"rx":90,"ry":0,"rz":0,"sx":3,"sy":1,"sz":3},
            "renderable":{"mesh":"mesh.plane","texture":"","visible":true,"r":0.6,"g":0.6,"b":0.6}}},
          {"id":"point","name":"Point","components":{
            "transform":{"x":0.4,"y":1.15,"z":-0.6,"rx":0,"ry":0,"rz":0,"sx":1,"sy":1,"sz":1},
            "light":{"kind":"point","enabled":true,"r":1,"g":0,"b":0,"intensity":3,"range":6,
                     "innerAngle":25,"outerAngle":30,"staticTransform":true,"bakeAlwaysOn":true}}}
        ]})";
    QByteArray worldSource(ROOM);
    if (hasNearLight == true)
    {
        // The near-light cap gives a value above the chart scale limit at one
        // corner, while both triangle centroids remain well within bounds.
        worldSource.replace("\"x\":0.4,\"y\":1.15,\"z\":-0.6", "\"x\":1.5,\"y\":0.261,\"z\":1.5");
    }
    QByteArray schema;
    QString error;
    WorldDocument world;
    REQUIRE(ReadBuiltInWorldAsset(QStringLiteral("world.schema.json"), schema, error) == true);
    REQUIRE(world.LoadSchema(schema, error) == true);
    if (worldPath.isEmpty() == false)
    {
        QSaveFile file(worldPath);
        REQUIRE(file.open(QIODevice::WriteOnly) == true);
        REQUIRE(file.write(worldSource) == worldSource.size());
        REQUIRE(file.commit() == true);
        QFile saved(worldPath);
        REQUIRE(saved.open(QIODevice::ReadOnly) == true);
        worldSource = saved.readAll();
    }
    REQUIRE(world.Load(worldSource, error) == true);
    RenderScene scene;
    REQUIRE(RenderScene::Load(root, world, scene, error) == true);
    REQUIRE(scene.Lit == true);
    REQUIRE(scene.AlwaysOnLightIds.size() == 1);
    scene.HasStartView = true;
    scene.StartView.EyeWorld = {0, 1.45, 3.5};
    scene.StartView.TargetWorld = {0, .85, -1.5};
    scene.StartView.UpWorld = {0, 1, 0};
    constexpr float32 VERTICAL_FOV_RADIANS = .8F;
    scene.StartView.VerticalFov = VERTICAL_FOV_RADIANS;
    return scene;
}

void WaitForFrames(RenderPreview& inoutPreview, const PreviewViewport& viewport)
{
    constexpr uint64 SETTLE_FRAMES = 3;
    const uint64 frame = viewport.PresentedFrames();
    REQUIRE(inoutPreview.GoToStartView() == true);
    REQUIRE(QTest::qWaitFor(
                [&]() {
                    static_cast<void>(inoutPreview.GoToStartView());
                    return viewport.PresentedFrames() >= frame + SETTLE_FRAMES;
                },
                FRAME_DEADLINE_MS) == true);
}

QImage ReadPresentedFrame()
{
    for (QWindow* window : QGuiApplication::allWindows())
    {
        if (window->objectName() == QStringLiteral("LudusGpuViewport") && window->isExposed() == true)
        {
            return static_cast<QQuickWindow*>(window)->grabWindow();
        }
    }
    return {};
}

void SaveCapture(const QImage& image, const QString& name)
{
    const QString directory = qEnvironmentVariable("LUDUS_CORNER_BAKE_CAPTURE_DIR");
    if (directory.isEmpty() == false)
    {
        REQUIRE(QDir().mkpath(directory) == true);
        REQUIRE(image.save(QDir(directory).filePath(name)) == true);
    }
}

float32 SampleRed(const QImage& image, const rr::ViewDescription& view, math::Vector3 positionWorld)
{
    const math::Vector4 clip = view.WorldToClip * math::Vector4{positionWorld.X, positionWorld.Y, positionWorld.Z, 1};
    const QPoint positionPixel(
        static_cast<int32>((.5F + .5F * clip.X / clip.W) * static_cast<float32>(image.width())),
        static_cast<int32>((.5F - .5F * clip.Y / clip.W) * static_cast<float32>(image.height())));
    REQUIRE(image.rect().contains(positionPixel) == true);
    const QColor sample = image.pixelColor(positionPixel);
    return rr::InvertPbrNeutral(
               {math::DecodeSrgb(sample.redF()), math::DecodeSrgb(sample.greenF()), math::DecodeSrgb(sample.blueF())})
        .X;
}

float32 MeasureSeam(RenderPreview& inoutPreview, const QImage& image)
{
    REQUIRE(image.isNull() == false);
    rr::ViewDescription view;
    QString error;
    REQUIRE(inoutPreview.DescribeView(static_cast<uint32>(image.width()),
                                      static_cast<uint32>(image.height()),
                                      view,
                                      error) == true);
    constexpr float32 FLOOR_HEIGHT_METRES = .25F;
    constexpr float32 EDGE_OFFSET_METRES = .06F;
    const float32 first = SampleRed(image, view, {EDGE_OFFSET_METRES, FLOOR_HEIGHT_METRES, -EDGE_OFFSET_METRES});
    const float32 second = SampleRed(image, view, {-EDGE_OFFSET_METRES, FLOOR_HEIGHT_METRES, EDGE_OFFSET_METRES});
    return math::Abs(first - second);
}

float64 MeasureGpuFrameMilliseconds(RenderPreview& inoutPreview)
{
    constexpr qsizetype SAMPLE_COUNT = 15;
    if (inoutPreview.SetGpuProfilingEnabled(true) == false)
    {
        WARN("Native device does not expose viewport GPU timestamps");
        return 0;
    }
    QList<uint64> samples;
    const QMetaObject::Connection connection =
        QObject::connect(&inoutPreview,
                         &RenderPreview::GpuProfileSample,
                         &inoutPreview,
                         [&samples](uint64, uint64, uint64, uint64 durationNanoseconds, bool isValid) {
                             if (isValid == true)
                             {
                                 samples.append(durationNanoseconds);
                             }
                         });
    // Identical camera for both distributions; requesting the start view
    // keeps the normal frame pump active during the measurements.
    const bool hasSamples = QTest::qWaitFor(
        [&]() {
            static_cast<void>(inoutPreview.GoToStartView());
            return samples.size() >= SAMPLE_COUNT;
        },
        FRAME_DEADLINE_MS);
    QObject::disconnect(connection);
    static_cast<void>(inoutPreview.SetGpuProfilingEnabled(false));
    CHECK(hasSamples == true);
    if (samples.isEmpty() == true)
    {
        return 0;
    }
    std::sort(samples.begin(), samples.end());
    return static_cast<float64>(samples[samples.size() / 2]) / NANOSECONDS_PER_MILLISECOND;
}

QSharedPointer<const WorldSurfaceBake> WaitForBake(RenderPreview& inoutPreview, WorldSurfaceBakeMode mode)
{
    REQUIRE(QTest::qWaitFor(
                [&]() {
                    const QSharedPointer<const WorldSurfaceBake> bake = inoutPreview.GetSurfaceBake();
                    return bake.isNull() == false && bake->Mode == mode;
                },
                FRAME_DEADLINE_MS) == true);
    return inoutPreview.GetSurfaceBake();
}

void WaitForPublishedMode(const RenderPreview& preview, WorldSurfaceBakeMode mode)
{
    REQUIRE(QTest::qWaitFor(
                [&]() {
                    const QString status = preview.Status();
                    return status.contains(QStringLiteral("always-on lighting baked")) == true &&
                           status.contains(QStringLiteral("(corner charts)")) ==
                               (mode == WorldSurfaceBakeMode::Corners) &&
                           status.contains(QStringLiteral("(bounce only, direct lighting live)")) ==
                               (mode == WorldSurfaceBakeMode::BounceOnlyCorners);
                },
                FRAME_DEADLINE_MS) == true);
}

float32 ReadChartCornerRed(const WorldSurfaceChart& chart, uint32 triangle, uint32 corner)
{
    namespace format = ludus::content::scene_format;
    constexpr uint32 FLOOR_TRIANGLES = 2;
    const format::BakeChartLayout layout{chart.Width, chart.Height, FLOOR_TRIANGLES};
    float32 u = 0;
    float32 v = 0;
    REQUIRE(format::TryGetBakeChartUv(layout, triangle, corner, u, v) == true);
    const usize texelBytes = rr::GetStaticLightingChartTexelBytes(chart.Format);
    const usize column = static_cast<usize>(u * static_cast<float32>(chart.Width));
    const usize row = static_cast<usize>(v * static_cast<float32>(chart.Height));
    const usize offset = row * chart.GetRowBytes() + column * texelBytes;
    const uint8* const pixels = reinterpret_cast<const uint8*>(chart.Pixels.constData());
    if (chart.Format == ludus::graphics::rhi::RasterFormat::Rgba8Unorm)
    {
        constexpr float32 UNORM8_RANGE = 255;
        return static_cast<float32>(pixels[offset]) / UNORM8_RANGE * chart.Scale.X;
    }
    uint16 half = 0;
    REQUIRE(TryReadLittleEndian({pixels + offset, sizeof(half)}, half) == true);
    return static_cast<float32>(std::bit_cast<qfloat16>(half)) * chart.Scale.X;
}

float32 ReportRawFloorSeam(const WorldSurfaceBake& bake, const RenderScene& scene)
{
    for (qsizetype i = 0; i < scene.Objects.size(); ++i)
    {
        if (scene.Objects[i].Name != QStringLiteral("Floor"))
        {
            continue;
        }
        const WorldSurfaceChart& chart = bake.Charts[i];
        // Built-in floor indices (0,1,2) and (0,2,3) share vertices 0 and 2.
        const float32 first = .5F * (ReadChartCornerRed(chart, 0, 0) + ReadChartCornerRed(chart, 0, 2));
        const float32 second = .5F * (ReadChartCornerRed(chart, 1, 0) + ReadChartCornerRed(chart, 1, 1));
        WARN("World " << scene.Identity.toHex().toStdString() << " bake " << bake.LightingKey.toHex().toStdString()
                      << " placement " << scene.Definition->Objects[static_cast<usize>(i)].SourceId
                      << " source triangles 0,1 midpoint irradiance " << first << ',' << second);
        return math::Abs(first - second);
    }
    FAIL("Missing floor placement");
    return 0;
}

qsizetype CountChartBytes(const WorldSurfaceBake& bake)
{
    qsizetype bytes = 0;
    for (const WorldSurfaceChart& chart : bake.Charts)
    {
        bytes += chart.Pixels.size();
    }
    return bytes;
}
} // namespace

TEST_CASE("Native World Lit presents signed charts and preserves its last bake while replacing them",
          "[.render-native][corner-chart]")
{
    REQUIRE(PreviewViewport::GetPresentation() == ViewportPresentation::SharedDevice);
    QTemporaryDir project;
    REQUIRE(project.isValid() == true);
    RenderPreview preview;
    PreviewViewport viewport(&preview);
    viewport.resize(WIDTH, HEIGHT);
    viewport.show();
    REQUIRE(QTest::qWaitForWindowExposed(&viewport) == true);
    preview.SetShading(PreviewShading::Lit);
    preview.SetSurfaceBakeMode(WorldSurfaceBakeMode::Centroid);
    const QString worldPath = project.filePath(QStringLiteral("room.world.json"));
    preview.SetSurfaceBakeWorldPath(worldPath);
    const RenderScene scene = LoadChartRoom(project.path(), false);
    REQUIRE(preview.SetScene(scene) == true);
    REQUIRE(preview.Start() == true);
    const QSharedPointer<const WorldSurfaceBake> centroid = WaitForBake(preview, WorldSurfaceBakeMode::Centroid);
    WaitForPublishedMode(preview, WorldSurfaceBakeMode::Centroid);
    WaitForFrames(preview, viewport);
    const QImage centroidFrame = ReadPresentedFrame();
    SaveCapture(centroidFrame, QStringLiteral("centroid.png"));
    const float32 centroidSeam = MeasureSeam(preview, centroidFrame);
    const float64 centroidGpuMs = MeasureGpuFrameMilliseconds(preview);
    REQUIRE(preview.SaveSurfaceBake() == true);

    preview.SetSurfaceBakeMode(WorldSurfaceBakeMode::Corners);
    preview.Tick();
    CHECK(preview.GetSurfaceBake() == centroid);
    CHECK(ReadPresentedFrame() == centroidFrame);
    const QSharedPointer<const WorldSurfaceBake> corner = WaitForBake(preview, WorldSurfaceBakeMode::Corners);
    WaitForPublishedMode(preview, WorldSurfaceBakeMode::Corners);
    WaitForFrames(preview, viewport);
    const QImage cornerFrame = ReadPresentedFrame();
    SaveCapture(cornerFrame, QStringLiteral("corners.png"));
    const float32 cornerSeam = MeasureSeam(preview, cornerFrame);
    const float64 cornerGpuMs = MeasureGpuFrameMilliseconds(preview);
    CHECK(centroid->LightingKey == corner->LightingKey);
    CHECK(corner->LightingKey == preview_lighting::MakeKey(scene));
    const float32 centroidChartSeam = ReportRawFloorSeam(*centroid, scene);
    const float32 cornerChartSeam = ReportRawFloorSeam(*corner, scene);
    CHECK(cornerChartSeam < centroidChartSeam);
    CHECK(centroidSeam > .02F);
    CHECK(cornerSeam < centroidSeam);
    CHECK(CountChartBytes(*corner) == 2 * CountChartBytes(*centroid));
    WARN("room seam centroid=" << centroidSeam << " corners=" << cornerSeam
                               << " chart bytes=" << CountChartBytes(*centroid) << '/' << CountChartBytes(*corner)
                               << " median GPU ms=" << centroidGpuMs << '/' << cornerGpuMs
                               << " bake wall ms=" << float64(centroid->BuildNanoseconds) / NANOSECONDS_PER_MILLISECOND
                               << '/' << float64(corner->BuildNanoseconds) / NANOSECONDS_PER_MILLISECOND);

    REQUIRE(preview.SaveSurfaceBake() == true);
    WorldSurfaceBakeState reopened;
    reopened.SetMode(WorldSurfaceBakeMode::Corners);
    reopened.SetWorldPath(worldPath);
    reopened.SetScene(scene);
    const QSharedPointer<const WorldSurfaceBake> saved = reopened.GetReady();
    REQUIRE(saved.isNull() == false);
    REQUIRE(saved->Charts.size() == corner->Charts.size());
    for (qsizetype i = 0; i < saved->Charts.size(); ++i)
    {
        CHECK(saved->Charts[i].Pixels == corner->Charts[i].Pixels);
        CHECK(saved->Charts[i].Format == corner->Charts[i].Format);
    }

    preview.SetSurfaceBakeMode(WorldSurfaceBakeMode::Centroid);
    static_cast<void>(WaitForBake(preview, WorldSurfaceBakeMode::Centroid));
    WaitForPublishedMode(preview, WorldSurfaceBakeMode::Centroid);
    WaitForFrames(preview, viewport);
    CHECK(MeasureSeam(preview, ReadPresentedFrame()) == centroidSeam);
    preview.SetSurfaceBakeMode(WorldSurfaceBakeMode::Corners);
    static_cast<void>(WaitForBake(preview, WorldSurfaceBakeMode::Corners));
    WaitForPublishedMode(preview, WorldSurfaceBakeMode::Corners);
    WaitForFrames(preview, viewport);
    CHECK(MeasureSeam(preview, ReadPresentedFrame()) == cornerSeam);

    const QImage beforeBounce = ReadPresentedFrame();
    preview.SetSurfaceBakeMode(WorldSurfaceBakeMode::BounceOnlyCorners);
    preview.Tick();
    const QSharedPointer<const WorldSurfaceBake> retained = preview.GetSurfaceBake();
    REQUIRE(retained.isNull() == false);
    CHECK(retained->Mode == WorldSurfaceBakeMode::Corners);
    CHECK(ReadPresentedFrame() == beforeBounce);
    const QSharedPointer<const WorldSurfaceBake> bounce = WaitForBake(preview, WorldSurfaceBakeMode::BounceOnlyCorners);
    WaitForPublishedMode(preview, WorldSurfaceBakeMode::BounceOnlyCorners);
    WaitForFrames(preview, viewport);
    const QImage bounceFrame = ReadPresentedFrame();
    REQUIRE(bounceFrame.isNull() == false);
    rr::ViewDescription view;
    QString error;
    REQUIRE(preview.DescribeView(static_cast<uint32>(bounceFrame.width()),
                                 static_cast<uint32>(bounceFrame.height()),
                                 view,
                                 error) == true);
    // The light falls well inside the floor footprint. Its live term restores
    // the hotspot that interpolation from the distant corners misses.
    constexpr math::Vector3 HOTSPOT_WORLD{.4F, .25F, -.6F};
    CHECK(SampleRed(bounceFrame, view, HOTSPOT_WORLD) > SampleRed(cornerFrame, view, HOTSPOT_WORLD));
    CHECK(CountChartBytes(*bounce) == CountChartBytes(*corner));
    REQUIRE(preview.SaveSurfaceBake() == true);
    reopened.SetMode(WorldSurfaceBakeMode::BounceOnlyCorners);
    const QSharedPointer<const WorldSurfaceBake> savedBounce = reopened.GetReady();
    REQUIRE(savedBounce.isNull() == false);
    CHECK(savedBounce->Mode == WorldSurfaceBakeMode::BounceOnlyCorners);
    REQUIRE(savedBounce->Charts.size() == bounce->Charts.size());
    for (qsizetype i = 0; i < savedBounce->Charts.size(); ++i)
    {
        CHECK(savedBounce->Charts[i].Pixels == bounce->Charts[i].Pixels);
    }

    preview.SetSurfaceBakeMode(WorldSurfaceBakeMode::Centroid);
    const RenderScene nearLight = LoadChartRoom(project.path(), true);
    REQUIRE(preview.SetScene(nearLight) == true);
    const QSharedPointer<const WorldSurfaceBake> last = WaitForBake(preview, WorldSurfaceBakeMode::Centroid);
    REQUIRE(last->LightingKey == preview_lighting::MakeKey(nearLight));
    WaitForFrames(preview, viewport);
    const QImage beforeFailure = ReadPresentedFrame();
    REQUIRE(beforeFailure.isNull() == false);
    preview.SetSurfaceBakeMode(WorldSurfaceBakeMode::Corners);
    REQUIRE(QTest::qWaitFor(
                [&]() { return preview.GetSurfaceBakeFailure().contains(QStringLiteral("Keeping the previous bake")); },
                FRAME_DEADLINE_MS) == true);
    CHECK(preview.GetSurfaceBake() == last);
    WaitForFrames(preview, viewport);
    CHECK(ReadPresentedFrame() == beforeFailure);
    preview.Stop();
}

TEST_CASE("Native World Lit replays the fixed-mip surface chart minification baseline",
          "[.render-native][lightmap-minification]")
{
    REQUIRE(PreviewViewport::GetPresentation() == ViewportPresentation::SharedDevice);
    QTemporaryDir project;
    REQUIRE(project.isValid() == true);
    const QString worldPath = project.filePath(QStringLiteral("surface-chart-room.world.json"));
    RenderScene scene = LoadChartRoom(project.path(), false, worldPath);
    scene.StartView.TargetWorld = {0, .25, 0};

    RenderPreview preview;
    PreviewViewport viewport(&preview);
    viewport.resize(WIDTH, HEIGHT);
    viewport.show();
    REQUIRE(QTest::qWaitForWindowExposed(&viewport) == true);
    preview.SetShading(PreviewShading::Lit);
    preview.SetSurfaceBakeWorldPath(worldPath);
    REQUIRE(preview.SetScene(scene) == true);
    REQUIRE(preview.Start() == true);

    // Keep the eye on the same ray while the floor diagonal recedes through
    // the pixel grid. Keep the early frames for comparison with the subpixel
    // motion at the far end of the replay.
    constexpr usize POSE_COUNT = 24;
    constexpr float32 NEAR_DISTANCE_METRES = 5;
    constexpr float32 DISTANCE_RATIO = 1.25F;
    const QString directory = qEnvironmentVariable("LUDUS_LIGHTMAP_MIP_CAPTURE_DIR");
    if (directory.isEmpty() == false)
    {
        REQUIRE(QDir().mkpath(directory) == true);
        QFile authoredWorld(worldPath);
        REQUIRE(authoredWorld.open(QIODevice::ReadOnly) == true);
        const QByteArray contents = authoredWorld.readAll();
        QSaveFile captureWorld(QDir(directory).filePath(QStringLiteral("surface-chart-room.world.json")));
        REQUIRE(captureWorld.open(QIODevice::WriteOnly) == true);
        REQUIRE(captureWorld.write(contents) == contents.size());
        REQUIRE(captureWorld.commit() == true);
    }

    for (const WorldSurfaceBakeMode mode : {WorldSurfaceBakeMode::Centroid, WorldSurfaceBakeMode::Corners})
    {
        const bool hasCorners = mode == WorldSurfaceBakeMode::Corners;
        preview.SetSurfaceBakeMode(mode);
        const QSharedPointer<const WorldSurfaceBake> bake = WaitForBake(preview, mode);
        WaitForPublishedMode(preview, mode);
        CHECK(bake->LightingKey == preview_lighting::MakeKey(scene));
        REQUIRE(preview.SaveSurfaceBake() == true);
        WorldSurfaceBakeState reopened;
        reopened.SetMode(mode);
        reopened.SetWorldPath(worldPath);
        reopened.SetScene(scene);
        const QSharedPointer<const WorldSurfaceBake> saved = reopened.GetReady();
        REQUIRE(saved.isNull() == false);
        CHECK(saved->LightingKey == bake->LightingKey);
        REQUIRE(saved->Charts.size() == bake->Charts.size());
        for (qsizetype chartIndex = 0; chartIndex < bake->Charts.size(); ++chartIndex)
        {
            CHECK(saved->Charts[chartIndex].Pixels == bake->Charts[chartIndex].Pixels);
        }

        float32 distance = NEAR_DISTANCE_METRES;
        QImage previous;
        for (usize pose = 0; pose < POSE_COUNT; ++pose)
        {
            const uint64 frame = viewport.PresentedFrames();
            REQUIRE(preview.GoToStartView() == true);
            preview.SetFocusDistance(distance);
            const uint64 cameraRevision = preview.GetCameraRevision();
            CAPTURE(pose, distance);
            const bool hasPresented = QTest::qWaitFor(
                [&]() {
                    const WorldLightingFrame lighting = viewport.GetPresentedWorldLightingFrame();
                    return viewport.PresentedFrames() > frame && lighting.CameraRevision == cameraRevision &&
                           lighting.BakeKey == bake->LightingKey;
                },
                FRAME_DEADLINE_MS);
            INFO(preview.Status().toStdString());
            REQUIRE(hasPresented == true);
            CHECK(preview.GetFocusDistance() == distance);
            CHECK(preview.GetSurfaceBake() == bake);
            const QImage image = ReadPresentedFrame();
            REQUIRE(image.isNull() == false);
            if (pose == 1)
            {
                CHECK(image != previous);
            }
            if (pose == 0)
            {
                previous = image;
            }
            if (directory.isEmpty() == false)
            {
                const QString fileName =
                    QStringLiteral("%1-%2.png")
                        .arg(hasCorners == true ? QStringLiteral("corners") : QStringLiteral("centroid"))
                        .arg(pose);
                REQUIRE(image.save(QDir(directory).filePath(fileName)) == true);
            }
            distance *= DISTANCE_RATIO;
        }
        const float32 rawSeam = ReportRawFloorSeam(*bake, scene);
        WARN("fixed mip corner charts=" << hasCorners << " raw floor seam=" << rawSeam
                                        << " atlas bytes=" << CountChartBytes(*bake)
                                        << " median GPU ms=" << MeasureGpuFrameMilliseconds(preview) << " bake wall ms="
                                        << float64(bake->BuildNanoseconds) / NANOSECONDS_PER_MILLISECOND);
    }
    preview.Stop();
}
