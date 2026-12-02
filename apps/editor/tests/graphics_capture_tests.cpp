#include "internal/editor_commands.h"
#include "internal/graphics_capture_controller.h"
#include "internal/graphics_capture_panel.h"
#include "internal/profiling_panel.h"
#include "internal/render_graph_preview.h"
#include "internal/render_preview.h"
#include "internal/renderer_workspace.h"
#include "internal/world_workspace.h"

#include <ludus/graphics/rhi/graphics_capture.h>

#include <QAction>
#include <QComboBox>
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QImage>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QPushButton>
#include <QTemporaryDir>
#include <QTest>

#include <catch2/catch_test_macros.hpp>

// G4 editor capture controls; the contract is in docs/architecture/graphics-debugging.md,
// "Editor, hosted game and SDK workflow".

using namespace ludus::editor;
using namespace ludus::foundation;
namespace rhi = ludus::graphics::rhi;
namespace renderer = ludus::graphics::renderer;

namespace
{
[[nodiscard]] QStringList ListCaptures(const QString& root)
{
    return QDir(QDir(root).filePath(QStringLiteral("out/captures"))).entryList(QDir::Dirs | QDir::NoDotAndDotDot);
}
} // namespace

TEST_CASE("frame capture names its targets and refuses one it cannot capture without writing",
          "[graphics-capture][editor]")
{
    QTemporaryDir project;
    RenderPreview preview;
    GraphicsCaptureController controller(&preview);
    controller.SetProjectRoot(project.path());

    QList<GraphicsCaptureTargetOption> targets = controller.GetTargets();
    REQUIRE(targets.size() == 1);
    CHECK(targets[0].Role == rhi::GraphicsCaptureTargetRole::EditorViewport);
    CHECK(targets[0].ProducerIdentity == static_cast<uint64>(QCoreApplication::applicationPid()));
    CHECK(targets[0].IsAvailable == false);
    CHECK(targets[0].Reason.contains(QStringLiteral("no GPU device")) == true);

    CHECK(controller.Capture() == false);
    CHECK(controller.GetStatus() == QStringLiteral("Select a capture target."));
    controller.SelectTarget(targets[0]);
    CHECK(controller.Capture() == false);
    CHECK(controller.GetState() == GraphicsCaptureControlState::Failed);
    CHECK(controller.GetStatus() == targets[0].Reason);
    CHECK(controller.IsBusy() == false);
    CHECK(ListCaptures(project.path()).isEmpty() == true);

    // A game playing in the viewport is a separate target in its own process. The editor's
    // capture cannot show its draws, so it names the standalone fallback instead.
    controller.SetHostedProducer(4242, QStringLiteral("World Demo"));
    targets = controller.GetTargets();
    REQUIRE(targets.size() == 2);
    CHECK(targets[1].Role == rhi::GraphicsCaptureTargetRole::HostedProducer);
    CHECK(targets[1].ProducerIdentity == 4242);
    CHECK(targets[1].Label == QStringLiteral("Game playing in the viewport: World Demo (process 4242)"));
    CHECK(targets[1].IsAvailable == false);
    CHECK(targets[1].Reason.contains(QStringLiteral("standalone")) == true);
    controller.SelectTarget(targets[1]);
    CHECK(controller.Capture() == false);
    CHECK(controller.GetStatus() == targets[1].Reason);

    // A replacement game with the same name is a new target: the old selection never redirects.
    controller.SetHostedProducer(4343, QStringLiteral("World Demo"));
    CHECK(controller.GetSelectionProblem().contains(QStringLiteral("was replaced")) == true);
    CHECK(controller.Capture() == false);
    controller.SetHostedProducer(0, {});
    CHECK(controller.GetSelectionProblem().contains(QStringLiteral("no longer running")) == true);
    CHECK(controller.Capture() == false);
    CHECK(ListCaptures(project.path()).isEmpty() == true);

    // Another tool that owns the target refuses capture with its reason.
    controller.SelectTarget(controller.GetTargets()[0]);
    controller.SetBusyReason(QStringLiteral("A profiling recording is in progress. Stop it, then Capture."));
    CHECK(controller.GetSelectionProblem() ==
          QStringLiteral("A profiling recording is in progress. Stop it, then Capture."));
}

TEST_CASE("frame capture errors name the repair for each tool", "[graphics-capture][editor]")
{
    CHECK(GraphicsCaptureController::DescribeError(rhi::GraphicsCaptureError::RestartRequired,
                                                   rhi::GraphicsCaptureTool::Metal)
              .contains(QStringLiteral("MTL_CAPTURE_ENABLED=1")) == true);
    CHECK(GraphicsCaptureController::DescribeError(rhi::GraphicsCaptureError::ToolUnavailable,
                                                   rhi::GraphicsCaptureTool::RenderDoc)
              .contains(QStringLiteral("RenderDoc")) == true);
    for (uint8 error = static_cast<uint8>(rhi::GraphicsCaptureError::InvalidTarget);
         error <= static_cast<uint8>(rhi::GraphicsCaptureError::StaleIdentity);
         ++error)
    {
        const QString text = GraphicsCaptureController::DescribeError(static_cast<rhi::GraphicsCaptureError>(error),
                                                                      rhi::GraphicsCaptureTool::Metal);
        INFO(text.toStdString());
        CHECK(text.isEmpty() == false);
        CHECK(text.endsWith(QLatin1Char('.')) == true);
    }
}

TEST_CASE("profiling window shares the target with frame capture and excludes recording", "[graphics-capture][editor]")
{
    RenderPreview preview;
    QAction* record = CreateEditorCommand(PROFILING_RECORD_COMMAND, &preview);
    ProfilingPanel panel(&preview, record);
    GraphicsCapturePanel& capture = panel.GetCapturePanel();
    QComboBox* target = capture.findChild<QComboBox*>(QStringLiteral("graphicsCaptureTarget"));
    QPushButton* button = capture.findChild<QPushButton*>(QStringLiteral("graphicsCaptureButton"));
    QLabel* status = capture.findChild<QLabel*>(QStringLiteral("graphicsCaptureStatus"));
    REQUIRE(target != nullptr);
    REQUIRE(button != nullptr);
    REQUIRE(status != nullptr);
    REQUIRE(target->count() == 1);
    CHECK(target->currentText() == QStringLiteral("Editor scene viewport"));
    // Without a device the button is disabled and the status names the repair.
    CHECK(button->isEnabled() == false);
    CHECK(status->text().contains(QStringLiteral("no GPU device")) == true);
    CHECK(panel.findChild<QPushButton*>(QStringLiteral("graphicsCaptureOpen"))->isEnabled() == false);
    CHECK(panel.findChild<QPushButton*>(QStringLiteral("graphicsCaptureReveal"))->isEnabled() == false);
}

#if defined(LUDUS_EDITOR_GPU_PREVIEW) && !defined(LUDUS_EDITOR_BROWSER_PREVIEW)
namespace
{
[[nodiscard]] RenderScene MakeCaptureScene()
{
    RenderScene scene;
    scene.Identity = QByteArrayLiteral("capture-triangle");
    scene.AssetsIdentity = scene.Identity;
    PreviewMesh mesh;
    mesh.Id = QStringLiteral("triangle");
    mesh.Positions = {{-.5F, -.5F, .5F}, {.5F, -.5F, .5F}, {0, .5F, .5F}};
    mesh.Indices = {0, 1, 2};
    mesh.Normals = {{0, 0, 1}, {0, 0, 1}, {0, 0, 1}};
    scene.Meshes.append(mesh);
    PreviewObject object;
    object.Id = QStringLiteral("object");
    object.Mesh = 0;
    object.Tint = {1, 0, 0, 1};
    scene.Objects.append(object);
    return scene;
}
/// Start the preview on an offscreen device and wait for its first frame.
[[nodiscard]] bool StartPreview(RenderPreview& inoutPreview)
{
    inoutPreview.SetPresentationVisible(true);
    inoutPreview.Resize(64, 64);
    return inoutPreview.SetScene(MakeCaptureScene()) == true && inoutPreview.Start() == true &&
           inoutPreview.AdmitOffscreenDevice() == true &&
           QTest::qWaitFor([&inoutPreview]() { return inoutPreview.FrameAvailable(); }, 10000) == true;
}
/// Tick the preview, returning its frames, until the controller is no longer busy.
[[nodiscard]] bool DriveCapture(RenderPreview& inoutPreview, GraphicsCaptureController& inoutController)
{
    QElapsedTimer timer;
    timer.start();
    while (inoutController.IsBusy() == true && timer.elapsed() < 60000)
    {
        inoutPreview.Tick();
        ludus::graphics::renderer::ViewportFrame frame;
        ludus::graphics::renderer::ViewportImage image;
        if (inoutPreview.TakeFrame(frame, image) == true)
        {
            inoutPreview.ReleaseFrame(frame);
        }
        inoutController.Poll();
        QTest::qWait(1);
    }
    return inoutController.IsBusy() == false;
}
[[nodiscard]] QJsonObject ReadManifest(const QString& path)
{
    QFile file(path);
    return file.open(QIODevice::ReadOnly) == true ? QJsonDocument::fromJson(file.readAll()).object() : QJsonObject();
}
} // namespace

TEST_CASE("editor viewport capture records its target and a replaced device needs a fresh selection",
          "[.graphics-capture]")
{
    QTemporaryDir project;
    RenderPreview preview;
    REQUIRE(StartPreview(preview) == true);
    GraphicsCaptureController controller(&preview);
    controller.SetProjectRoot(project.path());
    controller.SetWorldIdentity(QDir(project.path()).filePath(QStringLiteral("worlds/Capture.luworld")));
    const GraphicsCaptureTargetOption first = controller.GetTargets()[0];
    INFO(first.Capability.toStdString() + " / " + first.Reason.toStdString());
    if (first.IsAvailable == false)
    {
        // Without MTL_CAPTURE_ENABLED=1 (or RenderDoc) the target explains the relaunch.
        CHECK(first.Reason.isEmpty() == false);
        SKIP("The capture tool is not attached to this process.");
    }
    controller.SelectTarget(first);
    REQUIRE(controller.Capture() == true);
    REQUIRE(DriveCapture(preview, controller) == true);
    INFO(controller.GetStatus().toStdString());
    REQUIRE(controller.GetState() == GraphicsCaptureControlState::Complete);
    const rhi::GraphicsCaptureReport& report = controller.GetReport();
    CHECK(report.Target.Role == rhi::GraphicsCaptureTargetRole::EditorViewport);
    CHECK(report.Target.SurfaceGeneration == preview.GetDeviceSerial());
    CHECK(report.CapturedFrame > report.RequestedFrame);
    const GraphicsCaptureResult result = controller.GetLastResult();
    CHECK(QFileInfo::exists(result.Artifact) == true);
    CHECK(QFileInfo(result.Directory).absolutePath() == QDir(project.path()).filePath(QStringLiteral("out/captures")));
    const QJsonObject manifest = ReadManifest(result.Manifest);
    CHECK(manifest.value(QStringLiteral("version")).toInt() == 4);
    CHECK(manifest.value(QStringLiteral("targetRole")).toString() == QStringLiteral("EditorViewport"));
    CHECK(manifest.value(QStringLiteral("targetName")).toString() == QStringLiteral("Editor scene viewport"));
    CHECK(manifest.value(QStringLiteral("producerIdentity")).toInteger() == QCoreApplication::applicationPid());
    CHECK(manifest.value(QStringLiteral("surfaceGeneration")).toInteger() ==
          static_cast<qint64>(preview.GetDeviceSerial()));
    CHECK(manifest.value(QStringLiteral("world")).toString() == QStringLiteral("worlds/Capture.luworld"));
    CHECK(manifest.value(QStringLiteral("capturedFrame")).toInteger() == static_cast<qint64>(report.CapturedFrame));
    // Capture never touched viewport publication.
    CHECK(preview.FrameAvailable() == true);

    // Cancelling an armed capture keeps the last drawable view and the last completed result.
    REQUIRE(controller.Capture() == true);
    controller.Poll();
    controller.Cancel();
    CHECK(controller.GetState() == GraphicsCaptureControlState::Cancelled);
    CHECK(controller.GetLastResult().Artifact == result.Artifact);
    CHECK(preview.FrameAvailable() == true);

    // Replace the device under the same label: the selection is stale and nothing is captured.
    preview.Stop();
    REQUIRE(StartPreview(preview) == true);
    const QStringList before = ListCaptures(project.path());
    CHECK(controller.GetSelectionProblem().contains(QStringLiteral("was replaced")) == true);
    CHECK(controller.Capture() == false);
    CHECK(ListCaptures(project.path()) == before);
    const GraphicsCaptureTargetOption current = controller.GetTargets()[0];
    CHECK(current.SurfaceGeneration != first.SurfaceGeneration);
    controller.SelectTarget(current);
    REQUIRE(controller.Capture() == true);
    REQUIRE(DriveCapture(preview, controller) == true);
    REQUIRE(controller.GetState() == GraphicsCaptureControlState::Complete);
    CHECK(ReadManifest(controller.GetLastResult().Manifest).value(QStringLiteral("surfaceGeneration")).toInteger() ==
          static_cast<qint64>(current.SurfaceGeneration));
    preview.Stop();
}
TEST_CASE("The selected World viewport retains its graph while taking a native capture", "[.world-graphics-capture]")
{
    const QString root = QFileInfo(qEnvironmentVariable("LUDUS_G5_WORLD_PROJECT")).canonicalFilePath();
    const QString packagePath = QFileInfo(qEnvironmentVariable("LUDUS_G5_RUNTIME_PACKAGE")).canonicalFilePath();
    if (root.isEmpty() == true || packagePath.isEmpty() == true)
    {
        SKIP("Set LUDUS_G5_WORLD_PROJECT and LUDUS_G5_RUNTIME_PACKAGE to the isolated selected-World fixture.");
    }
    constexpr int32 TIMEOUT_MILLISECONDS = 60000;
    const QDir project(root);
    const QString worldPath = project.filePath(QStringLiteral("patch.world.json"));
    const QString scenePath = project.filePath(QStringLiteral("patch.gltf"));
    const ToolingPaths tooling{QString::fromUtf8(LUDUS_TEST_PYTHON), {}, QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT)};
    RendererWorkspace rendererWorkspace(tooling);
    WorldWorkspace world(tooling, nullptr);
    world.UseProjectGraph(rendererWorkspace);
    rendererWorkspace.SetPreviewSource(&world.GetRenderPreview());
    QObject::connect(&world, &WorldWorkspace::RenderPreviewChanged, &rendererWorkspace, [&]() {
        rendererWorkspace.SetPreviewSource(&world.GetRenderPreview());
    });
    rendererWorkspace.SetProject(root, 1);
    rendererWorkspace.EnableWorldRendering();
    world.SetProject(root, 1);
    constexpr int32 WINDOW_WIDTH = 1000;
    constexpr int32 WINDOW_HEIGHT = 700;
    world.resize(WINDOW_WIDTH, WINDOW_HEIGHT);
    world.show();

    const auto waitFor = [&](const auto& isReady) {
        QElapsedTimer timer;
        timer.start();
        while (isReady() == false && timer.elapsed() < TIMEOUT_MILLISECONDS)
        {
            QTest::qWait(1);
            rendererWorkspace.ServicePreview();
        }
        return isReady();
    };
    REQUIRE(world.Open(worldPath) == true);
    if (ReadManifest(worldPath).contains(QStringLiteral("scene")) == false)
    {
        REQUIRE(world.ImportScene(scenePath) == true);
        REQUIRE(waitFor([&]() { return world.CanSave(); }) == true);
        REQUIRE(world.Save() == true);
        REQUIRE(waitFor([&]() { return world.IsSavePending() == false; }) == true);
        REQUIRE(QFileInfo::exists(worldPath) == true);
    }
    world.ResumePreview();
    const bool hasWorld = waitFor([&]() {
        const RenderPreview& source = world.GetRenderPreview();
        return source.Scene().Objects.isEmpty() == false && source.HasDevice() == true;
    });
    INFO(rendererWorkspace.GetRenderProblem().toStdString());
    REQUIRE(hasWorld == true);

    RenderPreview& preview = world.GetRenderPreview();
    rendererWorkspace.SetPreviewSource(&preview);
    rendererWorkspace.ServicePreview();
    preview.SetExposureMode(ViewportExposureMode::Graph);
    preview.SetStatisticsVisible(false);
    QJsonObject navigation = preview.Navigation();
    navigation.insert(QStringLiteral("camera"), QString());
    navigation.insert(QStringLiteral("eyeX"), 0);
    navigation.insert(QStringLiteral("eyeY"), 0);
    navigation.insert(QStringLiteral("eyeZ"), 2);
    navigation.insert(QStringLiteral("rotationX"), 0);
    navigation.insert(QStringLiteral("rotationY"), 0);
    navigation.insert(QStringLiteral("rotationZ"), 0);
    navigation.insert(QStringLiteral("rotationW"), 1);
    preview.RestoreNavigation(navigation);

    RenderGraphPreview* graphOrNull = rendererWorkspace.GetPreviewOrNull();
    REQUIRE(graphOrNull != nullptr);
    RenderGraphPreview& graph = *graphOrNull;
    graph.SetWorkLightEnabled(false);
    graph.SetDirectPresentation(false);
    QFile runtime(packagePath);
    REQUIRE(runtime.open(QIODevice::ReadOnly) == true);
    const QByteArray runtimeIdentity = QCryptographicHash::hash(runtime.readAll(), QCryptographicHash::Sha256).toHex();
    const QJsonObject metadata = ReadManifest(packagePath + QStringLiteral(".resources.json"));
    REQUIRE(metadata.value(QStringLiteral("runtime_sha256")).toString().toLatin1() == runtimeIdentity);
    RenderGraphPreviewSource source;
    source.RuntimeIdentity = runtimeIdentity;
    source.Generation = metadata.value(QStringLiteral("generation")).toString().toLatin1();
    REQUIRE(source.Generation.isEmpty() == false);
    const RenderGraphPreviewLoad loaded = graph.Load(packagePath, {}, source);
    REQUIRE((loaded == RenderGraphPreviewLoad::Staged || loaded == RenderGraphPreviewLoad::Waiting));
    const bool hasFrame = waitFor([&]() {
        return graph.HasPresentedCatalogue() == true && graph.GetActivePackagePath() == packagePath &&
               graph.GetImage().isNull() == false;
    });
    INFO(graph.GetStatus().toStdString());
    INFO(graph.GetActivePackagePath().toStdString());
    REQUIRE(hasFrame == true);
    REQUIRE(graph.GetActiveSource().RuntimeIdentity == runtimeIdentity);
    REQUIRE(graph.GetActiveSource().Generation == source.Generation);
    const QImage before = graph.GetImage();

    GraphicsCapturePanel panel(&preview);
    GraphicsCaptureController& controller = panel.GetController();
    controller.SetProjectRoot(root);
    controller.SetWorldIdentity(world.Path());
    QByteArray submittedGraph;
    bool hasDifferentSubmission = false;
    QObject::connect(&graph, &RenderGraphPreview::SubmissionRecorded, &panel, [&](const QByteArray& submission) {
        if (controller.IsBusy() == true)
        {
            hasDifferentSubmission = hasDifferentSubmission || submission != runtimeIdentity;
            submittedGraph = submission;
        }
    });
    QElapsedTimer captureTime;
    captureTime.start();
    panel.TriggerCapture();
    REQUIRE(controller.IsBusy() == true);
    // An unchanged raster graph is idle. Submit the accepted view again after arming.
    renderer::ViewDescription view;
    REQUIRE(graph.TryGetPresentedView(view) == true);
    REQUIRE(view.Exposure == renderer::ExposureMode::Graph);
    graph.SetCamera(view, graph.GetPresentedRevision() + 1);
    REQUIRE(waitFor([&]() { return controller.IsBusy() == false; }) == true);
    const qint64 captureMilliseconds = captureTime.elapsed();
    INFO(controller.GetStatus().toStdString());
    REQUIRE(controller.GetState() == GraphicsCaptureControlState::Complete);
    REQUIRE(submittedGraph == runtimeIdentity);
    REQUIRE(hasDifferentSubmission == false);
    REQUIRE(graph.GetActiveSource().RuntimeIdentity == runtimeIdentity);
    REQUIRE(graph.GetImage() == before);
    const GraphicsCaptureResult result = controller.GetLastResult();
    const QJsonObject manifest = ReadManifest(result.Manifest);
    CHECK(manifest.value(QStringLiteral("targetRole")).toString() == QStringLiteral("EditorViewport"));
    CHECK(manifest.value(QStringLiteral("world")).toString() == project.relativeFilePath(worldPath));
    CHECK(manifest.value(QStringLiteral("surfaceGeneration")).toInteger() ==
          static_cast<qint64>(preview.GetDeviceSerial()));
    CHECK(manifest.value(QStringLiteral("capturedFrame")).toInteger() == static_cast<qint64>(result.CapturedFrame));

    // The viewport still is a neighbouring frame. Native replay must inspect the captured export.
    const QDir evidence(result.Directory);
    REQUIRE(before.save(evidence.filePath(QStringLiteral("viewport.ppm"))) == true);
    const QJsonObject observation{
        {QStringLiteral("world"), project.relativeFilePath(worldPath)},
        {QStringLiteral("navigation"), navigation},
        {QStringLiteral("graphGeneration"), QString::fromLatin1(source.Generation)},
        {QStringLiteral("runtimeSha256"), QString::fromLatin1(runtimeIdentity)},
        {QStringLiteral("capturedFrame"), static_cast<qint64>(result.CapturedFrame)},
        {QStringLiteral("captureMilliseconds"), captureMilliseconds},
        {QStringLiteral("presentation"), QStringLiteral("offscreen viewport readback")},
        {QStringLiteral("viewportWidth"), before.width()},
        {QStringLiteral("viewportHeight"), before.height()},
    };
    QFile observationFile(evidence.filePath(QStringLiteral("viewport-observation.json")));
    const QByteArray bytes = QJsonDocument(observation).toJson();
    REQUIRE(observationFile.open(QIODevice::WriteOnly | QIODevice::NewOnly) == true);
    REQUIRE(observationFile.write(bytes) == bytes.size());
    world.StopPreview();
    rendererWorkspace.SetPreviewSource(nullptr);
}
#endif
