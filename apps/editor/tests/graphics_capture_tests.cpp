#include "internal/editor_commands.h"
#include "internal/graphics_capture_controller.h"
#include "internal/graphics_capture_panel.h"
#include "internal/hosted_capture_client.h"
#include "internal/profiling_panel.h"
#include "internal/render_graph_preview.h"
#include "internal/render_preview.h"
#include "internal/renderer_workspace.h"
#include "internal/world_workspace.h"

#include <ludus/graphics/rhi/graphics_capture.h>

#include <QAction>
#include <QCheckBox>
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
namespace platform = ludus::platform;

[[nodiscard]] QStringList ListCaptures(const QString& root)
{
    return QDir(QDir(root).filePath(QStringLiteral("out/captures"))).entryList(QDir::Dirs | QDir::NoDotAndDotDot);
}

/// A game playing in the viewport, scripted: it records requests and delivers chosen reports.
class ScriptedCaptureTarget final : public HostedCaptureTarget
{
public:
    /// A game window connects as process `producer` in Play session `session`.
    // Producer then session, as HostedCaptureTarget reports them.
    // NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
    void Connect(uint64 producer, uint64 session)
    {
        mProducer = producer;
        mSession = session;
        Requests.clear();
    }
    /// The game goes away; the sink learns that the channel ended.
    void End()
    {
        mProducer = 0;
        mSession = 0;
        HostedCaptureSink* sinkOrNull = mSinkOrNull;
        mSinkOrNull = nullptr;
        if (sinkOrNull != nullptr)
        {
            sinkOrNull->EndCaptureChannel();
        }
    }
    void Deliver(const platform::HostedCaptureReport& report)
    {
        REQUIRE(mSinkOrNull != nullptr);
        mSinkOrNull->AcceptCaptureReport(report);
    }
    [[nodiscard]] bool IsCaptureConnected() const noexcept override
    {
        return mProducer != 0;
    }
    [[nodiscard]] platform::HostedEndpointStatus
    SendCaptureRequest(const platform::HostedCaptureRequest& request) noexcept override
    {
        if (mProducer == 0)
        {
            return platform::HostedEndpointStatus::NotConnected;
        }
        Requests.append(request);
        return platform::HostedEndpointStatus::Ok;
    }
    [[nodiscard]] uint64 GetCaptureProducerIdentity() const noexcept override
    {
        return mProducer;
    }
    [[nodiscard]] uint64 GetCaptureSession() const noexcept override
    {
        return mSession;
    }
    void SetCaptureSink(HostedCaptureSink* sinkOrNull) noexcept override
    {
        mSinkOrNull = sinkOrNull;
    }
    /// Requests the game received since it connected.
    QList<platform::HostedCaptureRequest> Requests;

private:
    uint64 mProducer = 0;
    uint64 mSession = 0;
    HostedCaptureSink* mSinkOrNull = nullptr;
};

/// The game's answer to `request`, as its capture bridge gives it.
[[nodiscard]] platform::HostedCaptureReport
MakeAnswer(const platform::HostedCaptureRequest& request,
           platform::HostedCaptureState state,
           platform::HostedCaptureError error = platform::HostedCaptureError::None)
{
    platform::HostedCaptureReport report;
    report.Kind = request.Kind;
    report.Capture = request.Capture;
    report.Request = request.Request;
    report.State = state;
    report.Error = error;
    report.Tool = platform::HostedCaptureTool::Metal;
    if (request.Kind != platform::HostedCaptureRequestKind::Query)
    {
        report.RequestedFrame = 8;
    }
    const QByteArray name = QByteArrayLiteral("ludus_world_demo");
    for (qsizetype i = 0; i < name.size(); ++i)
    {
        report.ProducerName[static_cast<usize>(i)] = name[i];
    }
    return report;
}

/// Progress of `capture`: its frame 9 was presented as Present 41 of generation 2.
[[nodiscard]] platform::HostedCaptureReport MakeProgress(uint64 capture, platform::HostedCaptureState state)
{
    platform::HostedCaptureReport report;
    report.Kind = platform::HostedCaptureRequestKind::Capture;
    report.Capture = capture;
    report.State = state;
    report.Tool = platform::HostedCaptureTool::Metal;
    report.RequestedFrame = 8;
    if (state != platform::HostedCaptureState::Armed && state != platform::HostedCaptureState::Cancelled)
    {
        report.CapturedFrame = 9;
        report.HostedGeneration = 2;
        report.HostedSequence = 41;
    }
    report.IsManifestPublished = state == platform::HostedCaptureState::Complete;
    report.IsArtifactPreserved = state == platform::HostedCaptureState::Complete;
    return report;
}

/// The request directory a Capture names, under the project's out/captures/.
[[nodiscard]] QString GetRequestDirectory(const QString& project, const platform::HostedCaptureRequest& request)
{
    QString name;
    for (const uint8 byte : request.Directory)
    {
        name += QStringLiteral("%1").arg(byte, 2, 16, QLatin1Char('0'));
    }
    return QDir(project).filePath(QStringLiteral("out/captures/") + name);
}

/// Answer the outstanding Query of a newly connected game.
void AnswerQuery(ScriptedCaptureTarget& inoutGame,
                 platform::HostedCaptureError error = platform::HostedCaptureError::None)
{
    REQUIRE(inoutGame.Requests.isEmpty() == false);
    const platform::HostedCaptureRequest query = inoutGame.Requests.last();
    REQUIRE(query.Kind == platform::HostedCaptureRequestKind::Query);
    inoutGame.Deliver(MakeAnswer(query, platform::HostedCaptureState::Idle, error));
}

[[nodiscard]] GraphicsCaptureTargetOption GetHostedTarget(const GraphicsCaptureController& controller)
{
    const QList<GraphicsCaptureTargetOption> targets = controller.GetTargets();
    REQUIRE(targets.size() == 2);
    REQUIRE(targets[1].Role == rhi::GraphicsCaptureTargetRole::HostedProducer);
    return targets[1];
}
} // namespace

TEST_CASE("frame capture names its targets and refuses one it cannot capture without writing",
          "[graphics-capture][editor]")
{
    QTemporaryDir project;
    RenderPreview preview;
    // Declared before the controller, whose hosted capture client detaches from it on destruction.
    ScriptedCaptureTarget game;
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

    // A game playing in the viewport is a separate target in its own process, asked what a
    // capture would do. Until it answers, Capture waits; a game without a capture bridge names the
    // standalone fallback, since the editor's capture cannot show its draws.
    game.Connect(4242, 1);
    controller.SetHostedTarget(&game, QStringLiteral("World Demo"));
    targets = controller.GetTargets();
    REQUIRE(targets.size() == 2);
    CHECK(targets[1].Role == rhi::GraphicsCaptureTargetRole::HostedProducer);
    CHECK(targets[1].ProducerIdentity == 4242);
    CHECK(targets[1].SurfaceGeneration == 1);
    CHECK(targets[1].Label == QStringLiteral("Game playing in the viewport: World Demo (process 4242)"));
    CHECK(targets[1].IsAvailable == false);
    CHECK(targets[1].Reason.contains(QStringLiteral("Waiting for the game")) == true);
    platform::HostedCaptureReport unattached;
    unattached.Kind = platform::HostedCaptureRequestKind::Query;
    unattached.Result = platform::HostedCaptureResult::Unattached;
    unattached.Request = game.Requests.first().Request;
    game.Deliver(unattached);
    targets = controller.GetTargets();
    CHECK(targets[1].IsAvailable == false);
    CHECK(targets[1].Reason.contains(QStringLiteral("standalone")) == true);
    controller.SelectTarget(targets[1]);
    CHECK(controller.Capture() == false);
    CHECK(controller.GetStatus() == targets[1].Reason);

    // A replacement game, even with the same name, is a new target: the old selection never redirects.
    game.Connect(4343, 2);
    controller.SetHostedTarget(&game, QStringLiteral("World Demo"));
    CHECK(controller.GetSelectionProblem().contains(QStringLiteral("was replaced")) == true);
    CHECK(controller.Capture() == false);
    game.End();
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
TEST_CASE("a viewport chosen in the panel after its device starts is the current viewport", "[.graphics-capture]")
{
    QTemporaryDir project;
    RenderPreview preview;
    // The panel lists the viewport before its device exists, as when a World is still opening.
    GraphicsCapturePanel panel(&preview);
    GraphicsCaptureController& controller = panel.GetController();
    controller.SetProjectRoot(project.path());
    QComboBox* list = panel.findChild<QComboBox*>(QStringLiteral("graphicsCaptureTarget"));
    REQUIRE(list != nullptr);
    REQUIRE(list->count() > 0);
    REQUIRE(StartPreview(preview) == true);
    REQUIRE(preview.GetDeviceSerial() != 0);
    const int index = list->findText(QStringLiteral("Editor scene viewport"));
    REQUIRE(index >= 0);
    // The admitted device refreshed the list, and choosing the entry selects the running viewport.
    CHECK(list->itemData(index, Qt::ToolTipRole).toString().contains(QStringLiteral("no GPU device")) == false);
    list->setCurrentIndex(index);
    Q_EMIT list->activated(index);
    CHECK(controller.GetSelectedTarget().SurfaceGeneration == preview.GetDeviceSerial());
    CHECK(controller.GetSelectionProblem().contains(QStringLiteral("was replaced")) == false);
    if (controller.GetSelectedTarget().IsAvailable == false)
    {
        SKIP("The capture tool is not attached to this process.");
    }
    REQUIRE(controller.Capture() == true);
    REQUIRE(DriveCapture(preview, controller) == true);
    INFO(controller.GetStatus().toStdString());
    REQUIRE(controller.GetState() == GraphicsCaptureControlState::Complete);
    CHECK(ReadManifest(controller.GetLastResult().Manifest).value(QStringLiteral("surfaceGeneration")).toInteger() ==
          static_cast<qint64>(preview.GetDeviceSerial()));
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
    // The debounced live build of the default document can replace the SDK package after Load.
    rendererWorkspace.SetLivePreview(false);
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
    REQUIRE(manifest.value(QStringLiteral("producerIdentity")).toInteger() == QCoreApplication::applicationPid());
    REQUIRE(manifest.value(QStringLiteral("targetRole")).toString() == QStringLiteral("EditorViewport"));
    REQUIRE(manifest.value(QStringLiteral("world")).toString() == project.relativeFilePath(worldPath));
    REQUIRE(manifest.value(QStringLiteral("surfaceGeneration")).toInteger() ==
            static_cast<qint64>(preview.GetDeviceSerial()));
    REQUIRE(manifest.value(QStringLiteral("capturedFrame")).toInteger() == static_cast<qint64>(result.CapturedFrame));

    // The viewport still is a neighbouring frame. Native replay must inspect the captured export.
    const QDir evidence(result.Directory);
    REQUIRE(before.save(evidence.filePath(QStringLiteral("viewport.ppm"))) == true);
    const QJsonObject observation{
        {QStringLiteral("world"), project.relativeFilePath(worldPath)},
        {QStringLiteral("navigation"), navigation},
        {QStringLiteral("producerIdentity"), QCoreApplication::applicationPid()},
        {QStringLiteral("surfaceGeneration"), static_cast<qint64>(preview.GetDeviceSerial())},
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

TEST_CASE("a game playing in the viewport captures its own frame over its channel",
          "[graphics-capture][editor][hosted]")
{
    QTemporaryDir project;
    RenderPreview preview;
    // Declared before the controller, whose hosted capture client detaches from it on destruction.
    ScriptedCaptureTarget game;
    GraphicsCaptureController controller(&preview);
    controller.SetProjectRoot(project.path());
    game.Connect(4242, 7);
    controller.SetHostedTarget(&game, {});
    AnswerQuery(game);
    const GraphicsCaptureTargetOption hosted = GetHostedTarget(controller);
    CHECK(hosted.IsAvailable == true);
    // Without a name from the editor, the game's own answer names it.
    CHECK(hosted.Label == QStringLiteral("Game playing in the viewport: ludus_world_demo (process 4242)"));
    CHECK(hosted.Capability.contains(QStringLiteral("Metal capture (Xcode)")) == true);
    CHECK(hosted.Capability.contains(QStringLiteral("ready")) == true);

    // Capture names a fresh directory under the out/captures/ that Play gave the game.
    controller.SelectTarget(hosted);
    REQUIRE(controller.Capture() == true);
    CHECK(controller.GetState() == GraphicsCaptureControlState::Arming);
    REQUIRE(game.Requests.size() == 2);
    const platform::HostedCaptureRequest capture = game.Requests.last();
    CHECK(capture.Kind == platform::HostedCaptureRequestKind::Capture);
    CHECK(capture.DeadlineMilliseconds == rhi::DEFAULT_GRAPHICS_CAPTURE_DEADLINE_MILLISECONDS);
    const QString directory = GetRequestDirectory(project.path(), capture);
    CHECK(QFileInfo(directory).isDir() == true);
    CHECK(QDir(controller.GetLastDirectory()) == QDir(directory));

    game.Deliver(MakeAnswer(capture, platform::HostedCaptureState::Armed));
    CHECK(controller.GetState() == GraphicsCaptureControlState::Active);
    CHECK(controller.GetStatus().contains(QStringLiteral("captures its next frame")) == true);
    game.Deliver(MakeProgress(capture.Capture, platform::HostedCaptureState::Capturing));
    CHECK(controller.GetStatus().contains(QStringLiteral("Capturing frame 9")) == true);
    // The game writes its artifact and manifest, then reports Complete.
    QFile artifact(QDir(directory).filePath(QStringLiteral("ludus-capture-1-2.gputrace")));
    REQUIRE(artifact.open(QIODevice::WriteOnly) == true);
    artifact.close();
    QFile manifest(QDir(directory).filePath(QStringLiteral("ludus-capture-1-2.manifest.json")));
    REQUIRE(manifest.open(QIODevice::WriteOnly) == true);
    manifest.write(R"({"format": "ludus-graphics-capture", "version": 4, "artifact": "ludus-capture-1-2.gputrace"})");
    manifest.close();
    game.Deliver(MakeProgress(capture.Capture, platform::HostedCaptureState::Complete));
    REQUIRE(controller.GetState() == GraphicsCaptureControlState::Complete);
    const GraphicsCaptureResult& result = controller.GetLastResult();
    CHECK(QFileInfo(result.Artifact).fileName() == QStringLiteral("ludus-capture-1-2.gputrace"));
    CHECK(QFileInfo(result.Manifest).fileName() == QStringLiteral("ludus-capture-1-2.manifest.json"));
    CHECK(result.CapturedFrame == 9);
    CHECK(result.HostedSequence == 41);
    CHECK(controller.GetReport().Target.Role == rhi::GraphicsCaptureTargetRole::HostedProducer);
    CHECK(controller.GetReport().Target.ProducerIdentity == 4242);
    CHECK(controller.GetStatus().contains(QStringLiteral("frame 41 of surface generation 2")) == true);

    // A second capture is cancelled: the empty directory goes and the first result stays.
    REQUIRE(controller.Capture() == true);
    const platform::HostedCaptureRequest second = game.Requests.last();
    CHECK(second.Capture > capture.Capture);
    controller.Cancel();
    REQUIRE(game.Requests.last().Kind == platform::HostedCaptureRequestKind::Cancel);
    CHECK(game.Requests.last().Capture == second.Capture);
    game.Deliver(MakeAnswer(second, platform::HostedCaptureState::Armed));
    game.Deliver(MakeProgress(second.Capture, platform::HostedCaptureState::Cancelled));
    CHECK(controller.GetState() == GraphicsCaptureControlState::Cancelled);
    CHECK(QFileInfo::exists(GetRequestDirectory(project.path(), second)) == false);
    CHECK(controller.GetLastResult().HostedSequence == 41);
    // A late report of the first capture never touches the current state.
    game.Deliver(MakeProgress(capture.Capture, platform::HostedCaptureState::Failed));
    CHECK(controller.GetState() == GraphicsCaptureControlState::Cancelled);
    CHECK(controller.GetHostedClient().GetLateReports() == 1);
}

TEST_CASE("a capture pending for a replaced or departed game is never redirected", "[graphics-capture][editor][hosted]")
{
    QTemporaryDir project;
    RenderPreview preview;
    // Declared before the controller, whose hosted capture client detaches from it on destruction.
    ScriptedCaptureTarget game;
    GraphicsCaptureController controller(&preview);
    controller.SetProjectRoot(project.path());
    game.Connect(4242, 1);
    controller.SetHostedTarget(&game, QStringLiteral("World Demo"));
    AnswerQuery(game);
    controller.SelectTarget(GetHostedTarget(controller));
    REQUIRE(controller.Capture() == true);
    // The World viewport's device stopping leaves the game's request with the game.
    Q_EMIT preview.DeviceStopping();
    CHECK(controller.GetState() == GraphicsCaptureControlState::Arming);
    const platform::HostedCaptureRequest pending = game.Requests.last();
    game.Deliver(MakeAnswer(pending, platform::HostedCaptureState::Armed));
    REQUIRE(controller.GetState() == GraphicsCaptureControlState::Active);

    // Play restarts the game while the capture waits for a frame.
    game.Connect(4343, 2);
    controller.SetHostedTarget(&game, QStringLiteral("World Demo"));
    CHECK(controller.GetState() == GraphicsCaptureControlState::Failed);
    CHECK(controller.GetStatus().contains(QStringLiteral("replaced process 4242")) == true);
    CHECK(controller.GetStatus().contains(QStringLiteral("not redirected")) == true);
    // The new game was only asked what it can do; the old request directory is gone.
    REQUIRE(game.Requests.size() == 1);
    CHECK(game.Requests.first().Kind == platform::HostedCaptureRequestKind::Query);
    CHECK(QFileInfo::exists(GetRequestDirectory(project.path(), pending)) == false);
    // The old selection names both identities until the user selects the new game.
    CHECK(controller.GetSelectionProblem().contains(
              QStringLiteral("process 4242, generation 1 is now process 4343, generation 2")) == true);
    CHECK(controller.Capture() == false);
    CHECK(game.Requests.size() == 1);

    AnswerQuery(game);
    controller.SelectTarget(GetHostedTarget(controller));
    REQUIRE(controller.Capture() == true);
    CHECK(game.Requests.last().Kind == platform::HostedCaptureRequestKind::Capture);
    // The game quits before it answers.
    game.End();
    CHECK(controller.GetState() == GraphicsCaptureControlState::Failed);
    CHECK(controller.GetStatus().contains(QStringLiteral("stopped before its capture finished")) == true);
    CHECK(controller.GetTargets().size() == 1);
    CHECK(ListCaptures(project.path()).isEmpty() == true);
}

TEST_CASE("a game started without Metal capture enables it for the next Play", "[graphics-capture][editor][hosted]")
{
    RenderPreview preview;
    // Declared before the controller, whose hosted capture client detaches from it on destruction.
    ScriptedCaptureTarget game;
    GraphicsCaptureController controller(&preview);
    controller.SetHostedCaptureLayerEnabled(false);
    bool isLayerAnnounced = false;
    QObject::connect(&controller, &GraphicsCaptureController::HostedCaptureLayerChanged, [&](bool isEnabled) {
        isLayerAnnounced = isEnabled;
    });
    game.Connect(5151, 3);
    controller.SetHostedTarget(&game, {});
    AnswerQuery(game, platform::HostedCaptureError::RestartRequired);
    // The repair is safe and loses nothing, so it is applied; the reason names the remaining step.
    CHECK(GraphicsCaptureController::IsHostedCaptureLayerEnabled() == true);
    CHECK(isLayerAnnounced == true);
    const GraphicsCaptureTargetOption hosted = GetHostedTarget(controller);
    CHECK(hosted.IsAvailable == false);
    CHECK(hosted.Reason.contains(QStringLiteral("Stop and start Play again")) == true);

    // The Frame capture group's checkbox shows and changes the saved choice.
    GraphicsCapturePanel panel(&preview);
    QCheckBox* layer = panel.findChild<QCheckBox*>(QStringLiteral("graphicsCapturePlayLayer"));
    REQUIRE(layer != nullptr);
    CHECK(layer->isChecked() == true);
    layer->setChecked(false);
    CHECK(GraphicsCaptureController::IsHostedCaptureLayerEnabled() == false);
}

TEST_CASE("editor compositor capture covers one Qt frame on the viewport's device", "[.graphics-capture]")
{
    QTemporaryDir project;
    RenderPreview preview;
    REQUIRE(StartPreview(preview) == true);
    GraphicsCaptureController controller(&preview);
    controller.SetProjectRoot(project.path());
    QList<GraphicsCaptureTargetOption> targets = controller.GetTargets();
    REQUIRE(targets.size() == 2);
    // Without a Qt compositor on the device (readback presentation), it cannot be captured.
    CHECK(targets[1].Role == rhi::GraphicsCaptureTargetRole::EditorCompositor);
    CHECK(targets[1].IsAvailable == false);
    CHECK(targets[1].Reason.contains(QStringLiteral("does not composite")) == true);
    preview.SetCompositorAttached(true);
    const GraphicsCaptureTargetOption compositor = controller.GetTargets()[1];
    INFO(compositor.Capability.toStdString() + " / " + compositor.Reason.toStdString());
    CHECK(compositor.Capability.startsWith(QStringLiteral("Qt Quick on ")) == true);
    CHECK(compositor.ProducerIdentity == static_cast<uint64>(QCoreApplication::applicationPid()));
    CHECK(compositor.SurfaceGeneration == preview.GetDeviceSerial());
    if (compositor.IsAvailable == false)
    {
        SKIP("The capture tool is not attached to this process.");
    }
    uint32 frameRequests = 0;
    QObject::connect(&preview, &RenderPreview::CompositorFrameRequested, [&frameRequests]() { ++frameRequests; });
    controller.SelectTarget(compositor);
    REQUIRE(controller.Capture() == true);
    // Device frames alone never complete a compositor capture.
    for (int i = 0; i < 3; ++i)
    {
        preview.Tick();
        controller.Poll();
    }
    REQUIRE(controller.GetState() == GraphicsCaptureControlState::Active);
    CHECK(frameRequests > 0);
    // Qt's beforeFrameBegin and afterFrameEnd bracket one compositor frame; the viewport frame
    // it samples is drawn inside it.
    QElapsedTimer timer;
    timer.start();
    while (controller.IsBusy() == true && timer.elapsed() < 60000)
    {
        controller.Poll();
        preview.BeginCompositorFrame();
        preview.Tick();
        ludus::graphics::renderer::ViewportFrame frame;
        ludus::graphics::renderer::ViewportImage image;
        if (preview.TakeFrame(frame, image) == true)
        {
            preview.ReleaseFrame(frame);
        }
        preview.EndCompositorFrame(true);
        controller.Poll();
        QTest::qWait(1);
    }
    INFO(controller.GetStatus().toStdString());
    REQUIRE(controller.GetState() == GraphicsCaptureControlState::Complete);
    const GraphicsCaptureResult result = controller.GetLastResult();
    CHECK(QFileInfo::exists(result.Artifact) == true);
    const QJsonObject manifest = ReadManifest(result.Manifest);
    CHECK(manifest.value(QStringLiteral("targetRole")).toString() == QStringLiteral("EditorCompositor"));
    CHECK(manifest.value(QStringLiteral("targetName")).toString() == QStringLiteral("Editor compositor"));
    CHECK(manifest.value(QStringLiteral("captureScope")).toString() == QStringLiteral("external frame on the device"));
    CHECK(preview.FrameAvailable() == true);
    // Detaching the compositor makes it unavailable again.
    preview.SetCompositorAttached(false);
    CHECK(controller.GetTargets()[1].IsAvailable == false);
}

TEST_CASE("the standalone fallback captures the World in its own window and reads the player's manifest",
          "[graphics-capture][editor][standalone]")
{
    QTemporaryDir project;
    RenderPreview preview;
    GraphicsCaptureController controller(&preview);
    controller.SetProjectRoot(project.path());
    // Without a playable World the fallback names what to do first, and writes nothing.
    CHECK(controller.GetStandaloneProblem().isEmpty() == false);
    CHECK(controller.CaptureStandalone() == false);
    CHECK(ListCaptures(project.path()).isEmpty() == true);

    controller.SetStandaloneAvailability(true, {});
    QString requested;
    QObject::connect(&controller,
                     &GraphicsCaptureController::StandaloneCaptureRequested,
                     [&](const QString& directory) { requested = directory; });
    REQUIRE(controller.CaptureStandalone() == true);
    CHECK(controller.GetState() == GraphicsCaptureControlState::Arming);
    REQUIRE(requested.isEmpty() == false);
    CHECK(QFileInfo(requested).isDir() == true);
    CHECK(QFileInfo(requested).absolutePath() == QDir(project.path()).filePath(QStringLiteral("out/captures")));
    CHECK(controller.GetStandaloneProblem().contains(QStringLiteral("already in progress")) == true);
    // Play stops the World viewport's device to start the game in its own window. The game's request does not use
    // that device, so it keeps waiting for the game.
    Q_EMIT preview.DeviceStopping();
    CHECK(controller.GetState() == GraphicsCaptureControlState::Arming);
    controller.BeginStandaloneLaunch();
    CHECK(controller.GetState() == GraphicsCaptureControlState::Active);

    // The player publishes its artifact and manifest, then its Play job ends.
    QFile artifact(QDir(requested).filePath(QStringLiteral("ludus-capture-1-1.gputrace")));
    REQUIRE(artifact.open(QIODevice::WriteOnly) == true);
    artifact.close();
    QFile manifest(QDir(requested).filePath(QStringLiteral("ludus-capture-1-1.manifest.json")));
    REQUIRE(manifest.open(QIODevice::WriteOnly) == true);
    manifest.write(R"({"format": "ludus-graphics-capture", "version": 4, "artifact": "ludus-capture-1-1.gputrace",
        "targetRole": "Standalone", "targetName": "First-person player", "producerIdentity": 5151,
        "requestedFrame": 1, "capturedFrame": 2})");
    manifest.close();
    REQUIRE(QTest::qWaitFor([&controller]() { return controller.IsBusy() == false; }, 5000) == true);
    REQUIRE(controller.GetState() == GraphicsCaptureControlState::Complete);
    CHECK(controller.GetReport().Target.Role == rhi::GraphicsCaptureTargetRole::Standalone);
    CHECK(controller.GetReport().Target.ProducerIdentity == 5151);
    CHECK(controller.GetLastResult().TargetLabel == QStringLiteral("First-person player"));
    CHECK(controller.GetLastResult().CapturedFrame == 2);
    CHECK(controller.GetStatus().contains(QStringLiteral("standalone First-person player (process 5151)")) == true);
    // The job's end after completion changes nothing.
    controller.EndStandaloneLaunch({});
    CHECK(controller.GetState() == GraphicsCaptureControlState::Complete);

    // A player that exits without a capture fails it; the empty directory goes and the result stays.
    REQUIRE(controller.CaptureStandalone() == true);
    const QString failed = requested;
    controller.BeginStandaloneLaunch();
    controller.EndStandaloneLaunch({});
    CHECK(controller.GetState() == GraphicsCaptureControlState::Failed);
    CHECK(controller.GetStatus().contains(QStringLiteral("closed without a capture")) == true);
    CHECK(QFileInfo::exists(failed) == false);
    CHECK(controller.GetLastResult().CapturedFrame == 2);

    // A launch Play refuses ends with Play's reason.
    REQUIRE(controller.CaptureStandalone() == true);
    controller.EndStandaloneLaunch(QStringLiteral("Choose the World and spawn Play starts from."));
    CHECK(controller.GetStatus() == QStringLiteral("Choose the World and spawn Play starts from."));

    // Cancel stops the standalone Play job, and its end is a cancellation.
    bool isStopRequested = false;
    QObject::connect(&controller, &GraphicsCaptureController::StandaloneCaptureCancelRequested, [&]() {
        isStopRequested = true;
    });
    REQUIRE(controller.CaptureStandalone() == true);
    controller.BeginStandaloneLaunch();
    controller.Cancel();
    CHECK(isStopRequested == true);
    controller.EndStandaloneLaunch({});
    CHECK(controller.GetState() == GraphicsCaptureControlState::Cancelled);
}
