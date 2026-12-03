#include "internal/render_scene.h"
#include "internal/viewport_graph_capture.h"
#include "optical_fft_capture_fixture.h"

#include <ludus/graphics/rhi/device.h>

#include <QDir>
#include <QElapsedTimer>
#include <QThread>

#include <catch2/catch_test_macros.hpp>

namespace
{
using namespace ludus::editor;
using namespace ludus::test::wave_fft;
namespace rhi = ludus::graphics::rhi;
using Phase = renderer::RenderGraphCapturePhase;

RenderScene MakeApertureScene(float32 shiftWorld)
{
    RenderScene scene;
    PreviewMesh mesh;
    mesh.Id = QStringLiteral("Asymmetric aperture");
    for (const math::Vector3& positionWorld : POSITIONS_WORLD)
    {
        mesh.Positions.append(positionWorld);
        mesh.Normals.append(math::Vector3{0, 0, 1});
    }
    for (uint32 index : INDICES)
    {
        mesh.Indices.append(index);
    }
    scene.Meshes.append(mesh);
    scene.Surfaces.append(PreviewSurface{});
    PreviewObject screen;
    screen.Id = mesh.Id;
    screen.Surface = 0;
    screen.Transform.Translation.X = shiftWorld;
    scene.Objects.append(screen);
    scene.Identity = shiftWorld == 0 ? QByteArrayLiteral("Asymmetric aperture") : QByteArrayLiteral("Open replacement");
    return scene;
}

void RunCapture(ViewportGraphCapture& inoutCapture,
                rhi::DeviceHandle device,
                rhi::SurfaceHandle surface,
                const QString& packagePath,
                float32 shiftWorld)
{
    ViewportRasterSource source;
    source.PackagePath = packagePath;
    const QSize requested(EXTENT, EXTENT);
    QSize extent;
    QString error;
    const bool isLoaded = inoutCapture.Load(device, surface, source, {}, requested, 1, extent, error);
    INFO(error.toStdString());
    REQUIRE(isLoaded == true);
    REQUIRE(extent == requested);
    const bool hasBegun = inoutCapture.Begin(MakeApertureScene(shiftWorld), MakeView(), error);
    INFO(error.toStdString());
    REQUIRE(hasBegun == true);
    constexpr int64 TIMEOUT_MILLISECONDS = 180000;
    QElapsedTimer timeout;
    timeout.start();
    while (inoutCapture.IsRunning() == true && timeout.elapsed() < TIMEOUT_MILLISECONDS)
    {
        static_cast<void>(inoutCapture.Service());
        QThread::msleep(1);
    }
    REQUIRE(inoutCapture.IsRunning() == false);
}

void SaveCapture(const ViewportGraphCapture& capture, const QString& name)
{
    const QString directory = qEnvironmentVariable("LUDUS_WAVE_FFT_EDITOR_EVIDENCE");
    if (directory.isEmpty() == false)
    {
        QString error;
        const bool isSaved = capture.Save(QDir(directory).filePath(name), error);
        INFO(error.toStdString());
        REQUIRE(isSaved == true);
    }
}
} // namespace

TEST_CASE("Metal Editor reference capture resolves the optical FFT aperture and its replacement",
          "[editor][gpu][wave-fft-capture]")
{
    rhi::Shutdown();
    struct Session final
    {
        ~Session()
        {
            rhi::Shutdown();
        }
    } session;
    rhi::DeviceDescription request;
    request.Required.Compute = true;
    request.Required.PortableRaster = true;
    rhi::DeviceHandle device;
    rhi::SurfaceHandle surface;
    rhi::StartupInfo startup;
    const rhi::DeviceStatus started =
        rhi::CreateDevice({}, { .Width = EXTENT, .Height = EXTENT }, request, device, surface, &startup);
    if (started != rhi::DeviceStatus::Ready && startup.Error == rhi::StartupError::AdapterUnavailable)
    {
        SKIP("No Metal adapter");
    }
    REQUIRE(started == rhi::DeviceStatus::Ready);
    rhi::DeviceInfo information;
    REQUIRE(rhi::GetDeviceInfo(device, information) == rhi::DeviceStatus::Ready);
    REQUIRE(information.Startup.SelectedBackend == rhi::Backend::Metal);

    ViewportGraphCapture capture;
    RunCapture(capture, device, surface, QStringLiteral(LUDUS_WAVE_FFT_ADMITTED_PACKAGE), 0);
    INFO(capture.GetError().toStdString());
    REQUIRE(capture.GetPhase() == Phase::Complete);
    CHECK(IsCaptureMatched(capture.GetPixels(), APERTURE_FIELD_POWER) == true);
    SaveCapture(capture, QStringLiteral("editor-metal-optical-fft.lurgcap"));

    RunCapture(capture, device, surface, QStringLiteral(LUDUS_WAVE_FFT_ADMITTED_PACKAGE), SCREEN_SHIFT_WORLD);
    INFO(capture.GetError().toStdString());
    REQUIRE(capture.GetPhase() == Phase::Complete);
    CHECK(IsCaptureMatched(capture.GetPixels(), OPEN_FIELD_POWER) == true);
    SaveCapture(capture, QStringLiteral("editor-metal-optical-fft-replacement.lurgcap"));

    RunCapture(capture, device, surface, QStringLiteral(LUDUS_WAVE_FFT_UNSUPPORTED_PACKAGE), 0);
    INFO(capture.GetError().toStdString());
    CHECK(capture.GetPhase() == Phase::Failed);
    CHECK(capture.GetError().contains(QStringLiteral("failure colour")) == true);
    for (const renderer::RenderGraphCapturePixel& pixel : capture.GetPixels())
    {
        CHECK(pixel.Samples == 0);
    }
}
