#include "internal/playable_world.h"
#include "internal/render_scene.h"
#include "internal/viewport_graph_capture.h"
#include "internal/viewport_reference_capture.h"
#include "internal/world_document.h"

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/math/projection.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/graphics/rhi/device.h>

#include <QDir>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QJsonObject>
#include <QTest>

#include <catch2/catch_test_macros.hpp>

using namespace ludus::editor;
using namespace ludus::foundation;
namespace renderer = ludus::graphics::renderer;
namespace rhi = ludus::graphics::rhi;

namespace
{
constexpr int32 WIDTH = 24;
constexpr int32 HEIGHT = 16;
constexpr uint32 GRAPH_SAMPLES = 32;
constexpr uint32 REFERENCE_SAMPLES = 4096;
constexpr uint32 REFERENCE_DEPTH = 4;
constexpr int32 POLL_MILLISECONDS = 1;
constexpr int64 TIMEOUT_MILLISECONDS = 180'000;
constexpr uint64 SERVICE_NANOSECONDS = 8'000'000;
constexpr float32 NEAR_WORLD = 0.05F;
constexpr float32 FAR_WORLD = 20;

template <typename Predicate>
void WaitForFgWorld(Predicate isReady)
{
    QElapsedTimer timer;
    timer.start();
    while (isReady() == false && timer.elapsed() < TIMEOUT_MILLISECONDS)
    {
        QTest::qWait(POLL_MILLISECONDS);
    }
    REQUIRE(isReady() == true);
}

struct FgCaptureDevice final
{
    rhi::DeviceHandle Device;
    rhi::SurfaceHandle Surface;
    FgCaptureDevice()
    {
        rhi::Shutdown();
        rhi::DeviceDescription options;
        options.Required.PortableRaster = true;
        options.Required.Compute = true;
        REQUIRE(rhi::CreateDevice({}, { .Width = WIDTH * 2, .Height = HEIGHT * 2 }, options, Device, Surface) ==
                rhi::DeviceStatus::Ready);
    }
    ~FgCaptureDevice()
    {
        rhi::Shutdown();
    }
    FgCaptureDevice(const FgCaptureDevice&) = delete;
    FgCaptureDevice& operator=(const FgCaptureDevice&) = delete;
};

float64 CaptureFgReference(const FgCaptureDevice& device,
                           const RenderScene& scene,
                           const renderer::ViewDescription& view,
                           renderer::ReferenceTraversal traversal,
                           const QString& path)
{
    ViewportReferenceSettings settings;
    settings.LongSide = WIDTH;
    settings.Samples = REFERENCE_SAMPLES;
    settings.MaxDepth = REFERENCE_DEPTH;
    settings.Traversal = traversal;
    settings.ShouldCenterRays = true;
    ViewportReferenceCapture capture;
    QString error;
    const QSize extent(WIDTH, HEIGHT);
    REQUIRE(capture.Start(device.Device, device.Surface, scene, view, extent, settings, error) == true);
    WaitForFgWorld([&]() {
        const ViewportReferencePhase phase = capture.Service(SERVICE_NANOSECONDS);
        return phase == ViewportReferencePhase::Complete || phase == ViewportReferencePhase::Failed;
    });
    INFO(capture.GetError().toStdString());
    REQUIRE(capture.GetPhase() == ViewportReferencePhase::Complete);
    renderer::ReferenceCaptureInfo info;
    REQUIRE(capture.GetInfo(info) == true);
    CHECK(info.MinimumSamples == REFERENCE_SAMPLES);
    CHECK(info.InvalidContributions == 0);
    Array<renderer::ReferencePixel> pixels;
    REQUIRE(capture.CopyPixels(pixels, error) == true);
    REQUIRE(pixels.GetSize() == usize{WIDTH} * HEIGHT);
    REQUIRE(capture.Save(path, error) == true);
    constexpr uint32 TOP = 4;
    constexpr uint32 BOTTOM = 12;
    constexpr uint32 LEFT = 6;
    constexpr uint32 RIGHT = 17;
    float64 indirect = 0;
    for (uint32 y = TOP; y < BOTTOM; ++y)
    {
        for (uint32 x = LEFT; x < RIGHT; ++x)
        {
            indirect += static_cast<float64>(pixels[usize{y} * WIDTH + x].Indirect.X);
        }
    }
    return indirect / ((RIGHT - LEFT) * (BOTTOM - TOP));
}
} // namespace

// Supply the qualification's no-reuse visible-caustic package as LUDUS_FG_WORLD_PACKAGE.
TEST_CASE("The saved reflective photon World exports its composition and raw native captures", "[.guided-fg-world]")
{
    const QString directory = qEnvironmentVariable("LUDUS_FG_WORLD_OUTPUT");
    const QString package = qEnvironmentVariable("LUDUS_FG_WORLD_PACKAGE");
    const QFileInfo worldFile(qEnvironmentVariable("LUDUS_FG_WORLD_PATH"));
    REQUIRE(directory.isEmpty() == false);
    REQUIRE(QFileInfo::exists(package) == true);
    REQUIRE(QDir().mkpath(directory) == true);
    REQUIRE(worldFile.isFile() == true);
    const QDir output(QFileInfo(directory).canonicalFilePath());
    RenderScene scene;
    PreviewStartView camera;
    QString error;
    WorldDocument document;
    const bool isLoaded = LoadSavedProjectWorld(worldFile.absolutePath(), worldFile.fileName(), document, error);
    INFO(error.toStdString());
    REQUIRE(isLoaded == true);
    REQUIRE(TryParseStartView(document.SceneLevel().value(QStringLiteral("camera")).toObject(), camera) == true);
    const bool isExported = ExportCookedWorldScene(worldFile.absolutePath(),
                                                   document,
                                                   output.filePath(QStringLiteral("scene.luscn")),
                                                   output.filePath(QStringLiteral("scene.manifest.json")),
                                                   error,
                                                   &scene);
    INFO(error.toStdString());
    REQUIRE(isExported == true);

    renderer::ViewDescription view;
    view.CameraPosition = {static_cast<float32>(camera.EyeWorld.X),
                           static_cast<float32>(camera.EyeWorld.Y),
                           static_cast<float32>(camera.EyeWorld.Z)};
    const math::Vector3 targetWorld{static_cast<float32>(camera.TargetWorld.X),
                                    static_cast<float32>(camera.TargetWorld.Y),
                                    static_cast<float32>(camera.TargetWorld.Z)};
    math::Matrix4 worldToView;
    REQUIRE(math::TryLookAt(view.CameraPosition, targetWorld, camera.UpWorld, worldToView) ==
            math::MathStatus::Success);
    math::Matrix4 viewToClip;
    constexpr float32 ASPECT = static_cast<float32>(WIDTH) / HEIGHT;
    REQUIRE(math::TryPerspectiveReverseZ(camera.VerticalFov, ASPECT, NEAR_WORLD, FAR_WORLD, viewToClip) ==
            math::MathStatus::Success);
    for (math::Vector4& column : viewToClip.Columns)
    {
        column.Z = column.W - column.Z;
    }
    view.WorldToClip = viewToClip * worldToView;

    FgCaptureDevice device;
    ViewportRasterSource source;
    source.PackagePath = package;
    ViewportGraphCapture graph;
    QSize extent;
    REQUIRE(graph.Load(device.Device,
                       device.Surface,
                       source,
                       {},
                       QSize(WIDTH * 2, HEIGHT * 2),
                       GRAPH_SAMPLES,
                       extent,
                       error) == true);
    REQUIRE(extent == QSize(WIDTH, HEIGHT));
    REQUIRE(graph.Begin(scene, view, error) == true);
    WaitForFgWorld([&]() {
        static_cast<void>(graph.Service());
        return graph.IsRunning() == false;
    });
    INFO(graph.GetError().toStdString());
    REQUIRE(graph.GetPhase() == renderer::RenderGraphCapturePhase::Complete);
    CHECK(graph.GetInfo().MinimumSamples == GRAPH_SAMPLES);
    REQUIRE(graph.Save(output.filePath(QStringLiteral("editor-caustics.lurgcap")), error) == true);
    graph.Release();

    const float64 cpu = CaptureFgReference(device,
                                           scene,
                                           view,
                                           renderer::ReferenceTraversal::CpuOracle,
                                           output.filePath(QStringLiteral("editor-cpu.luhdr")));
    const float64 gpu = CaptureFgReference(device,
                                           scene,
                                           view,
                                           renderer::ReferenceTraversal::GpuCompute,
                                           output.filePath(QStringLiteral("editor-gpu.luhdr")));
    CAPTURE(cpu, gpu);
    REQUIRE(cpu > 0);
    constexpr float64 REFERENCE_RELATIVE_TOLERANCE = 0.01;
    CHECK(math::Abs(gpu - cpu) <= REFERENCE_RELATIVE_TOLERANCE * cpu);
}
