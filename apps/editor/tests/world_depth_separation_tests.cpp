#include "../../../tests/sdk_consumer/depth_separation/fixture.h"
#include "internal/level_workspace.h"
#include "internal/playable_world.h"
#include "internal/preview_viewport.h"
#include "internal/render_graph_defaults.h"
#include "internal/render_graph_preview.h"
#include "internal/render_preview.h"
#include "internal/renderer_workspace.h"
#include "internal/world_workspace.h"

#include <ludus/graphics/renderer/views.hpp>
#include <ludus/graphics/rhi/device.h>

#include <bit>

#include <QComboBox>
#include <QDataStream>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>
#include <QTest>
#include <catch2/catch_test_macros.hpp>

namespace
{
using namespace ludus::editor;
using namespace ludus::foundation;
namespace fixture = ludus::depth_separation_fixture;
namespace renderer = ludus::graphics::renderer;
namespace rhi = ludus::graphics::rhi;

void WriteReplayCamera(const QString& path, const renderer::ViewDescription& view)
{
    QFile file(path);
    REQUIRE(file.open(QIODevice::WriteOnly | QIODevice::Truncate) == true);
    QDataStream stream(&file);
    stream.setByteOrder(QDataStream::LittleEndian);
    for (const math::Vector4& column : view.WorldToClip.Columns)
    {
        stream << std::bit_cast<uint32>(column.X) << std::bit_cast<uint32>(column.Y) << std::bit_cast<uint32>(column.Z)
               << std::bit_cast<uint32>(column.W);
    }
    stream << std::bit_cast<uint32>(view.CameraPosition.X) << std::bit_cast<uint32>(view.CameraPosition.Y)
           << std::bit_cast<uint32>(view.CameraPosition.Z) << std::bit_cast<uint32>(view.CameraForward.X)
           << std::bit_cast<uint32>(view.CameraForward.Y) << std::bit_cast<uint32>(view.CameraForward.Z);
    REQUIRE(stream.status() == QDataStream::Ok);
    REQUIRE(file.flush() == true);
    REQUIRE(file.size() == static_cast<qint64>(fixture::CAMERA_FLOATS * sizeof(float32)));
}
} // namespace

TEST_CASE("Selected World presents saved far quads in reverse-Z",
          "[editor][render-graph][world-graph][world-depth-separation]")
{
    rhi::Shutdown();
    rhi::DeviceDescription description;
    description.Required.PortableRaster = true;
    rhi::DeviceHandle probeDevice;
    rhi::SurfaceHandle probeSurface;
    rhi::StartupInfo startup;
    const rhi::DeviceStatus admitted =
        rhi::CreateDevice({}, { .Width = 1, .Height = 1 }, description, probeDevice, probeSurface, &startup);
    rhi::Shutdown();
    if (admitted != rhi::DeviceStatus::Ready && startup.Error == rhi::StartupError::AdapterUnavailable)
    {
        SKIP("No GPU adapter on this host");
    }
    REQUIRE(admitted == rhi::DeviceStatus::Ready);
    QTemporaryDir project;
    REQUIRE(project.isValid() == true);
    const QDir root(QFileInfo(project.path()).canonicalFilePath());
    const QString source = root.filePath(QStringLiteral("quads.gltf"));
    REQUIRE(QFile::copy(QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT "/tests/scenes/renderer/depth_separation/quads.gltf"),
                        source) == true);

    RendererWorkspace workspace({});
    WorldWorkspace world;
    world.UseProjectGraph(workspace);
    workspace.SetPreviewSource(&world.GetRenderPreview());
    QObject::connect(&world, &WorldWorkspace::RenderPreviewChanged, &workspace, [&]() {
        workspace.SetPreviewSource(&world.GetRenderPreview());
    });
    workspace.EnableWorldRendering();
    workspace.SetProject(root.path(), 1);
    world.SetProject(root.path(), 1);
    world.resize(1000, 700);
    world.show();
    constexpr int32 TIMEOUT_MILLISECONDS = 120000;
    const auto waitFor = [&](const char* operation, const auto& isReady) {
        QElapsedTimer elapsed;
        elapsed.start();
        while (isReady() == false && elapsed.elapsed() < TIMEOUT_MILLISECONDS)
        {
            QTest::qWait(1);
            workspace.ServicePreview();
        }
        INFO(operation);
        INFO(workspace.GetStatusText().toStdString());
        INFO(workspace.GetRenderProblem().toStdString());
        REQUIRE(isReady() == true);
    };

    const QString worldPath = root.filePath(QStringLiteral("depth-separation.world.json"));
    REQUIRE(world.Create(worldPath) == true);
    REQUIRE(world.ImportScene(source) == true);
    waitFor("import", [&]() { return world.CanSave() == true; });
    REQUIRE(world.Save() == true);
    waitFor("save", [&]() { return world.Dirty() == false; });
    REQUIRE(world.Open(worldPath) == true);
    world.ResumePreview();

    LevelWorkspace* levelOrNull = world.findChild<LevelWorkspace*>();
    REQUIRE(levelOrNull != nullptr);
    QComboBox* sizeOrNull = levelOrNull->GetViewport().findChild<QComboBox*>(QStringLiteral("viewportSize"));
    REQUIRE(sizeOrNull != nullptr);
    const int32 fixedSize = sizeOrNull->findText(QStringLiteral("720p"));
    REQUIRE(fixedSize >= 0);
    sizeOrNull->setCurrentIndex(fixedSize);
    RenderGraphPreview* previewOrNull = workspace.GetPreviewOrNull();
    REQUIRE(previewOrNull != nullptr);
    previewOrNull->SetDirectPresentation(false);
    const QSize extent(fixture::WIDTH, fixture::HEIGHT);
    renderer::ViewDescription presented;
    waitFor("saved World extraction", [&]() { return world.GetRenderPreview().Scene().Objects.size() == 2; });
    waitFor("presentation", [&]() {
        return previewOrNull->GetImage().size() == extent && previewOrNull->TryGetPresentedView(presented) == true;
    });
    CAPTURE(levelOrNull->StatusText().toStdString(),
            previewOrNull->GetActivePackagePath().toStdString(),
            GetDefaultRenderGraphRuntime().toStdString(),
            previewOrNull->GetImage().width(),
            previewOrNull->GetImage().height());
    REQUIRE(world.GetRenderPreview().Scene().Objects.size() == 2);
    REQUIRE(workspace.IsUsingDefaultRenderer() == true);
    REQUIRE(previewOrNull->GetActivePackagePath() == GetDefaultRenderGraphRuntime());
    REQUIRE(previewOrNull->GetImage().size() == extent);
    REQUIRE(presented.Depth == renderer::DepthConvention::ReverseZ);
    REQUIRE(presented.InfiniteFar == false);
    REQUIRE(presented.OrthographicCamera == false);
    const QColor sample = previewOrNull->GetImage().pixelColor(fixture::SAMPLE_X, fixture::SAMPLE_Y);
    CAPTURE(sample.red(), sample.green(), sample.blue());
    REQUIRE(sample.red() >= fixture::MINIMUM_WINNER_CHANNEL);
    REQUIRE(sample.red() > sample.green());

    const QString exportPath = qEnvironmentVariable("LUDUS_DEPTH_SEPARATION_EXPORT");
    if (exportPath.isEmpty() == false)
    {
        const QDir output(exportPath);
        REQUIRE(QDir().mkpath(output.path()) == true);
        QString error;
        const bool isExported = ExportCookedWorldScene(root.path(),
                                                       world.Document(),
                                                       output.filePath(QStringLiteral("scene.luscn")),
                                                       output.filePath(QStringLiteral("scene.manifest.json")),
                                                       error);
        INFO(error.toStdString());
        REQUIRE(isExported == true);
        REQUIRE(previewOrNull->GetImage().save(output.filePath(QStringLiteral("world.png"))) == true);
        const QString savedPath = output.filePath(QStringLiteral("depth-separation.world.json"));
        REQUIRE(QFile::copy(worldPath, savedPath) == true);
        REQUIRE(QFile::copy(source, output.filePath(QStringLiteral("quads.gltf"))) == true);
        WriteReplayCamera(output.filePath(QStringLiteral("world-camera.bin")), presented);
        rhi::DeviceInfo device;
        REQUIRE(rhi::GetDeviceInfo(world.GetRenderPreview().GetDevice(), device) == rhi::DeviceStatus::Ready);
        const QJsonObject capture{
            {QStringLiteral("graph"), QStringLiteral("default/Default")},
            {QStringLiteral("graphPackage"), previewOrNull->GetActivePackagePath()},
            {QStringLiteral("depth"), QStringLiteral("reverse-Z")},
            {QStringLiteral("backend"), static_cast<int32>(device.Startup.SelectedBackend)},
            {QStringLiteral("adapter"), QString::fromUtf8(device.Adapter.Name.GetData())},
            {QStringLiteral("width"), static_cast<int32>(fixture::WIDTH)},
            {QStringLiteral("height"), static_cast<int32>(fixture::HEIGHT)},
            {QStringLiteral("sampleX"), static_cast<int32>(fixture::SAMPLE_X)},
            {QStringLiteral("sampleY"), static_cast<int32>(fixture::SAMPLE_Y)},
            {QStringLiteral("winner"), QStringLiteral("front")},
        };
        QFile record(output.filePath(QStringLiteral("world-capture.json")));
        REQUIRE(record.open(QIODevice::WriteOnly | QIODevice::Truncate) == true);
        const QByteArray json = QJsonDocument(capture).toJson();
        REQUIRE(record.write(json) == json.size());
    }
    world.StopPreview();
    workspace.SetPreviewSource(nullptr);
}
