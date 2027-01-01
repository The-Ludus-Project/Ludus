// Opening a World must prepare the engine default render graph once. Live Preview then keeps that generation, while an
// explicit preview, an edited graph and a restarted device still load another one.
#include "internal/builtin_world.h"
#include "internal/render_graph_defaults.h"
#include "internal/render_graph_live_build.h"
#include "internal/render_graph_preview.h"
#include "internal/render_preview.h"
#include "internal/renderer_workspace.h"
#include "internal/viewport_device_description.h"
#include "internal/world_document.h"
#include "internal/world_workspace.h"

#include "render_graph_helper_fixture.h"

#include <ludus/foundation/base/types.h>
#include <ludus/graphics/renderer/renderer.hpp>
#include <ludus/graphics/rhi/device.h>
#include <ludus/platform/entropy.h>

#include <QComboBox>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QPlainTextEdit>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QTextCursor>

#include <catch2/catch_test_macros.hpp>

namespace
{
using namespace ludus::editor;
using namespace ludus::foundation;
using namespace Qt::StringLiterals;
namespace rhi = ludus::graphics::rhi;

constexpr int32 WINDOW_WIDTH = 800;
constexpr int32 WINDOW_HEIGHT = 600;
constexpr int32 WAIT_MILLISECONDS = 60'000;
/// Longer than the delays of both Live Preview lanes, so a load that one of them starts has started.
constexpr int32 SETTLE_MILLISECONDS = 1000;
constexpr QLatin1StringView COLOR_SHADER = "main_shaders/color.lusl"_L1;

bool HasRasterDevice()
{
    rhi::DeviceHandle device;
    rhi::SurfaceHandle surface;
    rhi::StartupInfo failure;
    const rhi::DeviceStatus started =
        rhi::CreateDevice({}, { .Width = 1, .Height = 1 }, MakeViewportDeviceDescription(), device, surface, &failure);
    rhi::Shutdown();
    REQUIRE((started == rhi::DeviceStatus::Ready || failure.Error == rhi::StartupError::AdapterUnavailable) == true);
    return started == rhi::DeviceStatus::Ready;
}

/// Save a World with one cube. The built-in view, not the render graph, would draw a World without geometry.
void WriteWorld(const QString& path)
{
    QByteArray schema;
    QString error;
    REQUIRE(ReadBuiltInWorldAsset("world.schema.json"_L1, schema, error) == true);
    WorldDocument world;
    REQUIRE(world.LoadSchema(schema, error) == true);
    REQUIRE(world.New(error) == true);
    QString id;
    REQUIRE(CreateWorldObject(world, ludus::platform::GetSystemEntropySource(), "Cube"_L1, id, error) == true);
    QFile file(path);
    REQUIRE(file.open(QIODevice::WriteOnly) == true);
    const QByteArray bytes = world.Encode();
    REQUIRE(file.write(bytes) == bytes.size());
}

/// A World window over a project without a render graph, connected as the main window connects it.
struct DefaultGraphWorld final
{
    QTemporaryDir Project;
    RendererWorkspace Graphs{{QStringLiteral(LUDUS_TEST_PYTHON), {}, QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT)}};
    WorldWorkspace World;

    DefaultGraphWorld() = default;
    DefaultGraphWorld(const DefaultGraphWorld&) = delete;
    DefaultGraphWorld& operator=(const DefaultGraphWorld&) = delete;
    ~DefaultGraphWorld()
    {
        World.StopPreview();
        Graphs.SetPreviewSource(nullptr);
    }

    void Open()
    {
        REQUIRE(Project.isValid() == true);
        const QString root = QDir(Project.path()).canonicalPath();
        const QString path = QDir(root).filePath("default.world.json"_L1);
        WriteWorld(path);
        World.UseProjectGraph(Graphs);
        Graphs.SetPreviewSource(&World.GetRenderPreview());
        QObject::connect(&World, &WorldWorkspace::RenderPreviewChanged, &Graphs, [this]() {
            Graphs.SetPreviewSource(&World.GetRenderPreview());
        });
        Graphs.EnableWorldRendering();
        Graphs.SetProject(root, 1);
        World.SetProject(root, 1);
        World.resize(WINDOW_WIDTH, WINDOW_HEIGHT);
        World.show();
        REQUIRE(World.Open(path) == true);
        REQUIRE(WaitFor([this]() { return World.CanSave() == true; }) == true);
        World.ResumePreview();
    }

    template <typename Predicate>
    bool WaitFor(Predicate isReady)
    {
        QElapsedTimer timer;
        timer.start();
        while (isReady() == false && timer.elapsed() < WAIT_MILLISECONDS)
        {
            QTest::qWait(1);
            Graphs.ServicePreview();
        }
        return isReady();
    }

    /// Wait until count generations have activated and drawn, then until every automatic load would have started.
    void Settle(const QSignalSpy& activated, qsizetype count)
    {
        RenderGraphPreview& preview = GetPreview();
        const bool isDrawn = WaitFor([&]() {
            return activated.count() >= count && Graphs.IsJobActive() == false && preview.HasPendingWork() == false &&
                   preview.GetPresentedGeneration() == preview.GetReport().ActiveGeneration;
        });
        INFO(preview.GetStatus().toStdString());
        INFO(Graphs.GetStatusText().toStdString());
        REQUIRE(isDrawn == true);
        QElapsedTimer timer;
        timer.start();
        static_cast<void>(WaitFor([&]() { return timer.elapsed() >= SETTLE_MILLISECONDS; }));
        CHECK(activated.count() == count);
        CHECK(preview.HasPendingWork() == false);
    }

    RenderGraphPreview& GetPreview()
    {
        RenderGraphPreview* previewOrNull = Graphs.GetPreviewOrNull();
        REQUIRE(previewOrNull != nullptr);
        return *previewOrNull;
    }
};
} // namespace

TEST_CASE("Opening a World loads the default render graph once", "[editor][world-graph][default-preview-load]")
{
    REQUIRE(SETTLE_MILLISECONDS > RenderGraphLiveBuild::GetDraftIdleMilliseconds());
    rhi::Shutdown();
    if (HasRasterDevice() == false)
    {
        SKIP("[capability-unavailable:portable-raster] No native raster adapter");
    }
    DefaultGraphWorld opened;
    RenderGraphPreview& preview = opened.GetPreview();
    const QSignalSpy activated(&preview, &RenderGraphPreview::GenerationActivated);
    opened.Open();
    REQUIRE(opened.Graphs.IsLivePreviewEnabled() == true);
    qsizetype generations = 1;
    opened.Settle(activated, generations);
    // Every staged candidate takes the next serial, so this also counts one that never activated.
    CHECK(preview.GetReport().CandidateGeneration == 1);
    CHECK(preview.GetActivePackagePath() == GetDefaultRenderGraphRuntime());
    CHECK(opened.Graphs.IsUsingDefaultRenderer() == true);

    // Asking for the preview again is a request to load it, whichever command asks.
    REQUIRE(opened.Graphs.PreviewRuntime() == true);
    CHECK(preview.HasPendingWork() == true);
    opened.Settle(activated, ++generations);
    REQUIRE(opened.Graphs.BuildAndPreview() == true);
    CHECK(preview.HasPendingWork() == true);
    opened.Settle(activated, ++generations);

    // Turning Live Preview off and on again asks for nothing new.
    opened.Graphs.SetLivePreview(false);
    opened.Graphs.SetLivePreview(true);
    opened.Settle(activated, generations);

    // A new device owns none of the old generations.
    const uint64 device = opened.World.GetRenderPreview().GetDeviceSerial();
    REQUIRE(opened.Graphs.RestoreViewportPreview(false) == true);
    CHECK(opened.World.GetRenderPreview().GetDeviceSerial() > device);
    opened.Settle(activated, ++generations);
    CHECK(preview.GetReport().CandidateGeneration == 1);
    CHECK(preview.GetActivePackagePath() == GetDefaultRenderGraphRuntime());
}

TEST_CASE("Live Preview replaces the default render graph for an edit and restores it on Undo",
          "[editor][world-graph][default-preview-load]")
{
    const QString compiler = QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT "/out/shader-tools/slang/bin/slangc");
    if (QFileInfo(compiler).isExecutable() == false)
    {
        SKIP("Needs the prepared pinned Slang compiler");
    }
    rhi::Shutdown();
    if (HasRasterDevice() == false)
    {
        SKIP("[capability-unavailable:portable-raster] No native raster adapter");
    }
    QTemporaryDir tools;
    const QDir helper(QDir(tools.path()).filePath("shaders"_L1));
    tests::CopyRenderGraphBuildHelpers(helper.path());
    DefaultGraphWorld opened;
    RendererWorkspace& graphs = opened.Graphs;
    RenderGraphPreview& preview = opened.GetPreview();
    const QSignalSpy activated(&preview, &RenderGraphPreview::GenerationActivated);
    graphs.SetWorkerSocket({});
    opened.Open();
    graphs.SetBuildTools(helper.path(), compiler);
    const QString validator = QStringLiteral(LUDUS_EDITOR_TEST_SPIRV_VALIDATOR);
    if (QFileInfo(validator).isExecutable() == true)
    {
        RenderGraphBuildSettings settings = graphs.GetBuildSettings();
        settings.Tools.Validator = validator;
        graphs.SetBuildSettings(settings);
    }
    qsizetype generations = 1;
    opened.Settle(activated, generations);

    QComboBox* files = graphs.findChild<QComboBox*>("renderGraphSourceFile"_L1);
    QPlainTextEdit* source = graphs.findChild<QPlainTextEdit*>("renderGraphSource"_L1);
    REQUIRE(files != nullptr);
    REQUIRE(source != nullptr);
    files->setCurrentText(COLOR_SHADER);
    QTextCursor(source->document()).insertText("// edited\n"_L1);
    REQUIRE(graphs.IsDirty() == true);
    opened.Settle(activated, ++generations);
    CHECK(preview.GetActivePackagePath() == graphs.GetRuntimePackagePath());
    CHECK(graphs.IsUsingDefaultRenderer() == false);

    // The unedited default now comes from another input than the drawing generation, so it loads.
    graphs.Undo();
    REQUIRE(graphs.IsDirty() == false);
    opened.Settle(activated, ++generations);
    CHECK(preview.GetActivePackagePath() == GetDefaultRenderGraphRuntime());
    CHECK(graphs.IsUsingDefaultRenderer() == true);
}
