// G4 acceptance run of the editor's frame capture controls in the real editor, through the real Play path (graphics
// debugging G4, issue 1259). In order:
//   1. The World viewport is captured while the author navigates, resizes the window and edits the World.
//   2. Play in the viewport runs the first-person player, which captures its own frame; the Editor compositor is
//      captured as the control, which samples the game's image but not its draws.
//   3. Stopping Play with the game still selected disconnects it: Capture refuses with a reason and writes nothing.
//   4. A second Play replaces the player under the same name: the earlier selection is refused, a fresh one captures.
//   5. Play stops while a capture of the game is pending: the capture stays with that game or ends with a reason.
//   6. Capture in Standalone Window plays the World in its own window and captures it.
// After each step the World viewport still presents. See docs/architecture/graphics-debugging.md,
// "Editor, hosted game and SDK workflow".

#include "internal/controller.h"
#include "internal/graphics_capture_controller.h"
#include "internal/graphics_capture_panel.h"
#include "internal/main_window.h"
#include "internal/play_progress.h"
#include "internal/play_start.h"
#include "internal/render_preview.h"
#include "internal/render_scene.h"
#include "internal/world_workspace.h"

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/math/vector.hpp>
#include <ludus/gameplay/camera/camera.hpp>
#include <ludus/graphics/rhi/graphics_capture.h>

#include <QAction>
#include <QComboBox>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QPushButton>
#include <QScopeGuard>
#include <QTemporaryDir>
#include <QTest>

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>

namespace ludus::editor::tests
{
namespace
{
#if defined(LUDUS_FIRST_PERSON_PLAYER) && defined(LUDUS_EDITOR_EXECUTABLE)
namespace rhi = graphics::rhi;

/// Bounds that only decide when a hung project open, Play or capture fails.
constexpr int PROJECT_WAIT_MILLISECONDS = 120'000;
constexpr int PLAY_WAIT_MILLISECONDS = 600'000;
/// Time for the player to answer the editor's Query once it is controllable.
constexpr int ANSWER_WAIT_MILLISECONDS = 30'000;
/// One capture, including Metal's trace finalization; a standalone capture also prepares and plays the World.
constexpr int CAPTURE_WAIT_MILLISECONDS = 120'000;
constexpr int STANDALONE_WAIT_MILLISECONDS = 600'000;
/// How much of the end of Output a failed step shows.
constexpr qsizetype OUTPUT_SHOWN_CHARACTERS = 4000;
/// The name the first-person player gives its captures (PLAYER_PRODUCER_NAME in apps/first_person_player).
constexpr const char* PLAYER_NAME = "First-person player";
/// How far the author's navigation and spawn edit move during the viewport capture, in metres.
constexpr foundation::float64 EDIT_OFFSET_METRES = 1.5;
/// How much the author grows the window during the viewport capture, in pixels.
constexpr int RESIZE_PIXELS = 160;

/// The target with `role` as the Frame capture group lists it; role Unspecified when none is.
GraphicsCaptureTargetOption FindTarget(const GraphicsCaptureController& capture, rhi::GraphicsCaptureTargetRole role)
{
    for (const GraphicsCaptureTargetOption& target : capture.GetTargets())
    {
        if (target.Role == role)
        {
            return target;
        }
    }
    return {};
}

/// True once the listed game has answered whether it can capture.
bool HasHostedAnswer(const GraphicsCaptureController& capture)
{
    const GraphicsCaptureTargetOption target = FindTarget(capture, rhi::GraphicsCaptureTargetRole::HostedProducer);
    return target.Role == rhi::GraphicsCaptureTargetRole::HostedProducer && target.ProducerIdentity != 0 &&
           target.Capability.contains(QStringLiteral("asking the game")) == false;
}

/// Picks a target in the Frame capture group's list, as an author does; the panel keeps that choice.
void ChooseTarget(QComboBox& inoutList, const GraphicsCaptureTargetOption& target)
{
    const int index = inoutList.findText(target.Label);
    INFO("Target " << target.Label.toStdString());
    REQUIRE(index >= 0);
    inoutList.setCurrentIndex(index);
    Q_EMIT inoutList.activated(index);
}

QJsonObject ReadManifest(const QString& path)
{
    QFile file(path);
    REQUIRE(file.open(QIODevice::ReadOnly) == true);
    const QJsonDocument document = QJsonDocument::fromJson(file.readAll());
    REQUIRE(document.isObject() == true);
    return document.object();
}

/// Request directories under the project's out/captures/.
QStringList ListCaptureDirectories(const QString& root)
{
    return QDir(QDir(root).filePath(QStringLiteral("out/captures"))).entryList(QDir::Dirs | QDir::NoDotAndDotDot);
}

/// The manifest's fields a reader uses to identify a capture, for the run's record.
QJsonObject DescribeManifest(const QJsonObject& manifest, const QString& path)
{
    QJsonObject described{{QStringLiteral("manifest"), path}};
    for (const char* field : {"targetRole",
                              "targetName",
                              "producerIdentity",
                              "surfaceGeneration",
                              "world",
                              "hostedGeneration",
                              "hostedSequence",
                              "requestedFrame",
                              "capturedFrame",
                              "captureScope",
                              "artifact"})
    {
        described.insert(QLatin1String(field), manifest.value(QLatin1String(field)));
    }
    return described;
}
#endif

void RunPlayCapture([[maybe_unused]] bool shouldCompareMeshes)
{
#if !defined(LUDUS_FIRST_PERSON_PLAYER) || !defined(LUDUS_EDITOR_EXECUTABLE)
    SKIP("Needs the macOS Metal first-person player and the editor.");
#else
    // A disposable copy of a project: the case writes its ludus.start.json and captures under its out/captures/.
    const QString project = qEnvironmentVariable("LUDUS_PLAY_CAPTURE_PROJECT");
    const QString relativeWorld = qEnvironmentVariable("LUDUS_PLAY_CAPTURE_WORLD");
    const QString spawn = qEnvironmentVariable("LUDUS_PLAY_CAPTURE_SPAWN");
    if (project.isEmpty() == true || relativeWorld.isEmpty() == true || spawn.isEmpty() == true)
    {
        SKIP("Set LUDUS_PLAY_CAPTURE_PROJECT to a copy of a project, LUDUS_PLAY_CAPTURE_WORLD to its Starting World "
             "and LUDUS_PLAY_CAPTURE_SPAWN to a First Person Player key.");
    }
    if (QFileInfo(QStringLiteral(LUDUS_EDITOR_EXECUTABLE)).isExecutable() == false)
    {
        SKIP("Build ludus_editor: the Play job prepares the World with its --prepare-world.");
    }
    const QString root = QFileInfo(project).canonicalFilePath();
    const QString descriptor = QDir(root).filePath(QStringLiteral("ludus.project.json"));
    REQUIRE(QFileInfo(descriptor).isFile() == true);
    QString error;
    REQUIRE(WritePlayStartSettings(root,
                                   {
                                       .World = relativeWorld,
                                       .Controller = PlayController::FirstPerson,
                                       .Spawn = spawn,
                                       .Renderer = PlayRenderer::Raster,
                                   },
                                   error) == true);

    ToolingPaths tooling;
    tooling.PythonPath = QStringLiteral(LUDUS_TEST_PYTHON);
    tooling.AdapterPath = QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT "/scripts/python/editor_tool.py");
    tooling.ToolingRoot = QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT);
    tooling.BuiltInPlayerPath = QStringLiteral(LUDUS_FIRST_PERSON_PLAYER);
    tooling.EditorExecutablePath = QStringLiteral(LUDUS_EDITOR_EXECUTABLE);
    QTemporaryDir settings;
    REQUIRE(settings.isValid() == true);
    EditorController controller(tooling, nullptr, settings.filePath(QStringLiteral("recent.json")));
    MainWindow window(&controller, nullptr, settings.filePath(QStringLiteral("workspace.json")));
    window.show();
    controller.OpenProject(descriptor);
    QAction* play = window.findChild<QAction*>(QStringLiteral("play.start"));
    WorldWorkspace* world = window.findChild<WorldWorkspace*>();
    PlayProgressNotice* notice = window.findChild<PlayProgressNotice*>();
    GraphicsCapturePanel* panel = window.findChild<GraphicsCapturePanel*>();
    REQUIRE(play != nullptr);
    REQUIRE(world != nullptr);
    REQUIRE(notice != nullptr);
    REQUIRE(panel != nullptr);
    QPushButton* stop = notice->findChild<QPushButton*>(QStringLiteral("playProgressStop"));
    REQUIRE(stop != nullptr);
    QLabel* status = window.findChild<QLabel*>(QStringLiteral("workspaceStatus"));
    REQUIRE(status != nullptr);
    QComboBox* targetList = panel->findChild<QComboBox*>(QStringLiteral("graphicsCaptureTarget"));
    REQUIRE(targetList != nullptr);
    GraphicsCaptureController& capture = panel->GetController();
    REQUIRE(QTest::qWaitFor(
                [&] {
                    return play->isEnabled() == true && controller.State().OperationPhase == Phase::Idle &&
                           controller.State().Result.Kind != Outcome::None;
                },
                PROJECT_WAIT_MILLISECONDS) == true);
    // Play starts the player with Metal's capture layer, as Enable GPU capture in Play does.
    const bool wasLayerEnabled = GraphicsCaptureController::IsHostedCaptureLayerEnabled();
    capture.SetHostedCaptureLayerEnabled(true);
    const QScopeGuard restoreLayer(
        [&capture, wasLayerEnabled]() { capture.SetHostedCaptureLayerEnabled(wasLayerEnabled); });
    const PlayMode previousMode = world->GetPlayMode();
    world->SetPlayMode(PlayMode::InViewport);
    const QScopeGuard restoreMode([world, previousMode]() { world->SetPlayMode(previousMode); });
    const auto describe = [&]() {
        return QStringLiteral("Status: %1\nPlay notice stage: %2\nCapture status: %3\nOutput ends:\n%4")
            .arg(status->text())
            .arg(static_cast<int>(notice->GetStage()))
            .arg(capture.GetStatus(), controller.Log().Text().right(OUTPUT_SHOWN_CHARACTERS))
            .toStdString();
    };
    QJsonArray record;
    const auto note = [&](const QString& step, QJsonObject fields) {
        fields.insert(QStringLiteral("step"), step);
        fields.insert(QStringLiteral("status"), capture.GetStatus());
        record.append(fields);
    };
    // A point in the World viewport's presentation: its device and the frames that device has presented.
    struct Presented
    {
        foundation::uint64 Device = 0;
        foundation::uint64 Frames = 0;
    };
    const auto markPresented = [&]() {
        const RenderPreview& preview = world->GetRenderPreview();
        return Presented{ .Device = preview.GetDeviceSerial(), .Frames = preview.Frames() };
    };
    // The World viewport presents again: it is running and has presented a frame since `since`. A device started
    // after `since` counts its frames from zero, so any presented frame on it is new.
    const auto requireViewportPresents = [&](const Presented& since) {
        const RenderPreview& preview = world->GetRenderPreview();
        const bool isPresenting = QTest::qWaitFor(
            [&] {
                const bool isNewDevice = preview.GetDeviceSerial() != since.Device;
                return world->PreviewRunning() == true && preview.FrameAvailable() == true &&
                       preview.Frames() > (isNewDevice == true ? 0 : since.Frames);
            },
            PLAY_WAIT_MILLISECONDS);
        INFO(describe() << "\nPreview running: " << world->PreviewRunning()
                        << ", frame available: " << preview.FrameAvailable() << ", device " << preview.GetDeviceSerial()
                        << " (was " << since.Device << "), frames " << preview.Frames() << " (was " << since.Frames
                        << ")\nViewport: " << preview.Status().toStdString());
        REQUIRE(isPresenting == true);
    };
    // Waits for a capture to end and returns whether it completed.
    const auto awaitCapture = [&](int milliseconds) {
        const bool hasEnded = QTest::qWaitFor([&] { return capture.IsBusy() == false; }, milliseconds);
        INFO(describe());
        REQUIRE(hasEnded == true);
        return capture.GetState() == GraphicsCaptureControlState::Complete;
    };
    // Captures the chosen target and returns its published manifest.
    const auto captureChosen = [&]() {
        const bool isArmed = capture.Capture();
        INFO(describe() << "\nSelected: " << capture.GetSelectedTarget().Label.toStdString());
        REQUIRE(isArmed == true);
        const bool isComplete = awaitCapture(CAPTURE_WAIT_MILLISECONDS);
        INFO(describe());
        REQUIRE(isComplete == true);
        CHECK(QFileInfo::exists(capture.GetLastResult().Artifact) == true);
        return ReadManifest(capture.GetLastResult().Manifest);
    };
    // Plays in the viewport and returns the player as the Frame capture group lists it once it has answered.
    const auto playInViewport = [&]() {
        play->trigger();
        // Waits for the first controllable frame, or until Play ends without one.
        bool hasShownProgress = false;
        const bool isControllable = QTest::qWaitFor(
            [&] {
                const PlayProgressStage stage = notice->GetStage();
                hasShownProgress = hasShownProgress == true || stage != PlayProgressStage::Hidden;
                return stage == PlayProgressStage::Controllable ||
                       (hasShownProgress == true && stage == PlayProgressStage::Hidden);
            },
            PLAY_WAIT_MILLISECONDS);
        INFO(describe());
        REQUIRE(isControllable == true);
        REQUIRE(notice->GetStage() == PlayProgressStage::Controllable);
        REQUIRE(QTest::qWaitFor([&] { return HasHostedAnswer(capture); }, ANSWER_WAIT_MILLISECONDS) == true);
        const GraphicsCaptureTargetOption target = FindTarget(capture, rhi::GraphicsCaptureTargetRole::HostedProducer);
        INFO("Target: " << target.Label.toStdString() << "\nCapability: " << target.Capability.toStdString()
                        << "\nReason: " << target.Reason.toStdString());
        // The player answers capture requests itself, so the target is ready rather than "no capture support".
        REQUIRE(target.IsAvailable == true);
        CHECK(target.Label.contains(QLatin1String(PLAYER_NAME)) == true);
        return target;
    };
    const auto stopPlay = [&]() {
        stop->click();
        REQUIRE(QTest::qWaitFor(
                    [&] {
                        return controller.State().OperationPhase == Phase::Idle && play->isEnabled() == true &&
                               notice->GetStage() == PlayProgressStage::Hidden;
                    },
                    PLAY_WAIT_MILLISECONDS) == true);
    };

    const auto capturePlayer = [&](const GraphicsCaptureTargetOption& player) {
        ChooseTarget(*targetList, player);
        const QJsonObject game = captureChosen();
        REQUIRE(game.value(QStringLiteral("targetRole")).toString() == QStringLiteral("HostedProducer"));
        REQUIRE(game.value(QStringLiteral("targetName")).toString().contains(QLatin1String(PLAYER_NAME)) == true);
        REQUIRE(game.value(QStringLiteral("world")).toString() == relativeWorld);
        REQUIRE(static_cast<foundation::uint64>(game.value(QStringLiteral("producerIdentity")).toInteger()) ==
                player.ProducerIdentity);
        REQUIRE(game.value(QStringLiteral("hostedGeneration")).toInteger() > 0);
        REQUIRE(capture.GetLastResult().HostedSequence > 0);
        REQUIRE(static_cast<foundation::uint64>(game.value(QStringLiteral("hostedSequence")).toInteger()) ==
                capture.GetLastResult().HostedSequence);
        return game;
    };
    const auto captureStandalone = [&]() {
        REQUIRE(capture.GetStandaloneProblem().isEmpty() == true);
        const Presented beforeStandalone = markPresented();
        REQUIRE(capture.CaptureStandalone() == true);
        const bool isStandaloneComplete = awaitCapture(STANDALONE_WAIT_MILLISECONDS);
        {
            INFO(describe());
            REQUIRE(isStandaloneComplete == true);
        }
        const QJsonObject standaloneManifest = ReadManifest(capture.GetLastResult().Manifest);
        CHECK(standaloneManifest.value(QStringLiteral("targetRole")).toString() == QStringLiteral("Standalone"));
        CHECK(standaloneManifest.value(QStringLiteral("targetName")).toString() == QLatin1String(PLAYER_NAME));
        CHECK(standaloneManifest.value(QStringLiteral("world")).toString() == relativeWorld);
        note(QStringLiteral("standalone fallback"),
             DescribeManifest(standaloneManifest, capture.GetLastResult().Manifest));
        // Play pauses the World viewport while the game runs in its own window; it presents again once Play ends.
        REQUIRE(QTest::qWaitFor(
                    [&] { return controller.State().OperationPhase == Phase::Idle && play->isEnabled() == true; },
                    PLAY_WAIT_MILLISECONDS) == true);
        if (shouldCompareMeshes == false)
        {
            requireViewportPresents(beforeStandalone);
        }
    };

    REQUIRE(world->Open(QDir(root).filePath(relativeWorld)) == true);
    if (shouldCompareMeshes == true)
    {
        // Fix the widget size so the Play progress notice cannot resize the hosted surface.
        constexpr int WIDTH_POINTS = 640;
        constexpr int HEIGHT_POINTS = 480;
        QWidget* viewportOrNull = world->findChild<QWidget*>(QStringLiteral("worldSceneViewport"));
        REQUIRE(viewportOrNull != nullptr);
        viewportOrNull->setFixedSize(WIDTH_POINTS, HEIGHT_POINTS);
        REQUIRE(world->ImportScene(QDir(root).filePath(QStringLiteral("panel.gltf"))) == true);
        REQUIRE(QTest::qWaitFor([&] { return world->CanSave() == true && world->Dirty() == true; },
                                PROJECT_WAIT_MILLISECONDS) == true);
        REQUIRE(world->Save() == true);
        REQUIRE(QTest::qWaitFor([&] { return world->IsSavePending() == false && world->Dirty() == false; },
                                PROJECT_WAIT_MILLISECONDS) == true);
    }
    requireViewportPresents({});
    RenderPreview& preview = world->GetRenderPreview();
    // The viewport is listed once its device is admitted; until then it is listed with generation 0.
    const bool hasViewportDevice = QTest::qWaitFor(
        [&] {
            const GraphicsCaptureTargetOption listed =
                FindTarget(capture, rhi::GraphicsCaptureTargetRole::EditorViewport);
            return preview.HasDevice() == true && preview.GetDeviceSerial() != 0 &&
                   listed.SurfaceGeneration == preview.GetDeviceSerial();
        },
        PROJECT_WAIT_MILLISECONDS);
    {
        INFO(describe());
        REQUIRE(hasViewportDevice == true);
    }
    const GraphicsCaptureTargetOption viewport = FindTarget(capture, rhi::GraphicsCaptureTargetRole::EditorViewport);
    {
        // The editor's own targets need Metal's capture layer in the editor process (MTL_CAPTURE_ENABLED=1).
        INFO("Viewport: " << viewport.Label.toStdString() << " " << viewport.Reason.toStdString());
        REQUIRE(viewport.IsAvailable == true);
    }
    ChooseTarget(*targetList, viewport);
    if (shouldCompareMeshes == true)
    {
        // Use the fixture's unrotated spawn on both sides. Wait for the imported scene.
        RenderScene scene;
        foundation::math::Vector3d eyeWorld;
        const QJsonObject panelScene = ReadManifest(QDir(root).filePath(QStringLiteral("panel.gltf")));
        const qsizetype expectedObjects = panelScene.value(QStringLiteral("nodes")).toArray().size() + 1; // Floor.
        REQUIRE(QTest::qWaitFor(
                    [&] {
                        return world->GetPlaySpawnCheck(spawn, scene, eyeWorld) == true &&
                               scene.Objects.size() == expectedObjects;
                    },
                    PROJECT_WAIT_MILLISECONDS) == true);
        QJsonObject view = preview.Navigation();
        view.insert(QStringLiteral("camera"), QString());
        view.insert(QStringLiteral("eyeX"), eyeWorld.X);
        view.insert(QStringLiteral("eyeY"), eyeWorld.Y);
        view.insert(QStringLiteral("eyeZ"), eyeWorld.Z);
        view.insert(QStringLiteral("rotationX"), 0);
        view.insert(QStringLiteral("rotationY"), 0);
        view.insert(QStringLiteral("rotationZ"), 0);
        view.insert(QStringLiteral("rotationW"), 1);
        // Imported bounds can change the default near plane. Match the finite Play projection in PlayerWorld.
        constexpr foundation::float64 NEAR_METRES = 0.05;
        constexpr foundation::float64 FAR_METRES = 10000;
        view.insert(QStringLiteral("projection"),
                    static_cast<int>(gameplay::camera::CameraProjection::PerspectiveFinite));
        view.insert(QStringLiteral("near"), NEAR_METRES);
        view.insert(QStringLiteral("far"), FAR_METRES);
        view.insert(QStringLiteral("statistics"), false);
        preview.SetExposureMode(ViewportExposureMode::Graph);
        // The idle raster graph needs a camera submission after the controller arms.
        REQUIRE(capture.Capture() == true);
        preview.RestoreNavigation(view);
        const bool isComplete = awaitCapture(CAPTURE_WAIT_MILLISECONDS);
        INFO(describe());
        REQUIRE(isComplete == true);
        const QJsonObject editor = ReadManifest(capture.GetLastResult().Manifest);
        REQUIRE(editor.value(QStringLiteral("targetRole")).toString() == QStringLiteral("EditorViewport"));
        REQUIRE(editor.value(QStringLiteral("world")).toString() == relativeWorld);
        REQUIRE(static_cast<foundation::uint64>(editor.value(QStringLiteral("surfaceGeneration")).toInteger()) ==
                viewport.SurfaceGeneration);
        if (qEnvironmentVariableIntValue("LUDUS_MESH_CAPTURE_STANDALONE") == 1)
        {
            captureStandalone();
        }
        else
        {
            capturePlayer(playInViewport());
            stopPlay();
        }
        world->StopPreview();
        return;
    }

    // 1. The World viewport is captured while the author navigates, resizes the window and edits the World.
    {
        const bool isArmed = capture.Capture();
        INFO(describe() << "\nSelected: " << capture.GetSelectedTarget().Label.toStdString());
        REQUIRE(isArmed == true);
    }
    QJsonObject navigation = preview.Navigation();
    navigation.insert(QStringLiteral("eyeX"), navigation.value(QStringLiteral("eyeX")).toDouble() + EDIT_OFFSET_METRES);
    preview.RestoreNavigation(navigation);
    window.resize(window.width() + RESIZE_PIXELS, window.height() + RESIZE_PIXELS);
    REQUIRE(world->MovePlayerSpawn(spawn, {EDIT_OFFSET_METRES, EDIT_OFFSET_METRES, EDIT_OFFSET_METRES}) == true);
    const Presented atEdit = markPresented();
    const bool isViewportComplete = awaitCapture(CAPTURE_WAIT_MILLISECONDS);
    {
        INFO(describe());
        // A device replaced by the resize fails the request with a reason; a capture names the viewport it chose.
        if (isViewportComplete == true)
        {
            const QJsonObject manifest = ReadManifest(capture.GetLastResult().Manifest);
            CHECK(manifest.value(QStringLiteral("targetRole")).toString() == QStringLiteral("EditorViewport"));
            CHECK(manifest.value(QStringLiteral("world")).toString() == relativeWorld);
            CHECK(static_cast<foundation::uint64>(manifest.value(QStringLiteral("surfaceGeneration")).toInteger()) ==
                  viewport.SurfaceGeneration);
            note(QStringLiteral("viewport during navigation, resize and edit"),
                 DescribeManifest(manifest, capture.GetLastResult().Manifest));
        }
        else
        {
            CHECK(capture.GetStatus().isEmpty() == false);
            note(QStringLiteral("viewport during navigation, resize and edit"),
                 {{QStringLiteral("state"), static_cast<int>(capture.GetState())}});
        }
    }
    // The edit and the navigation stay as made and the viewport keeps presenting the edited World.
    CHECK(world->Dirty() == true);
    requireViewportPresents(atEdit);
    world->Undo();
    // Play saves a changed World first; the undone edit leaves the authored World, saved without a prompt.
    if (world->Dirty() == true)
    {
        REQUIRE(world->Save() == true);
        REQUIRE(QTest::qWaitFor([&] { return world->IsSavePending() == false && world->Dirty() == false; },
                                PROJECT_WAIT_MILLISECONDS) == true);
    }

    // 2. Play in the viewport: the player captures its own frame. The compositor is the control.
    const GraphicsCaptureTargetOption first = playInViewport();
    const QJsonObject firstManifest = capturePlayer(first);
    const QString firstManifestPath = capture.GetLastResult().Manifest;
    note(QStringLiteral("hosted player"), DescribeManifest(firstManifest, firstManifestPath));
    const GraphicsCaptureTargetOption compositor =
        FindTarget(capture, rhi::GraphicsCaptureTargetRole::EditorCompositor);
    {
        INFO("Compositor: " << compositor.Label.toStdString() << " " << compositor.Reason.toStdString());
        REQUIRE(compositor.IsAvailable == true);
    }
    ChooseTarget(*targetList, compositor);
    const QJsonObject compositorManifest = captureChosen();
    CHECK(compositorManifest.value(QStringLiteral("targetRole")).toString() == QStringLiteral("EditorCompositor"));
    CHECK(compositorManifest.value(QStringLiteral("captureScope")).toString() ==
          QStringLiteral("external frame on the device"));
    note(QStringLiteral("editor compositor while the player plays"),
         DescribeManifest(compositorManifest, capture.GetLastResult().Manifest));

    // 3. Stop with the game still selected: the selection names a process that is gone. Capture is refused with a
    // reason, nothing is written, and the compositor stays available but is never captured in its place.
    ChooseTarget(*targetList, first);
    const Presented beforeStop = markPresented();
    stopPlay();
    const QStringList directoriesBefore = ListCaptureDirectories(root);
    const QString compositorResult = capture.GetLastResult().Manifest;
    CHECK(capture.Capture() == false);
    CHECK(capture.GetStatus().contains(QStringLiteral("no longer running")) == true);
    CHECK(capture.IsBusy() == false);
    CHECK(ListCaptureDirectories(root) == directoriesBefore);
    CHECK(capture.GetLastResult().Manifest == compositorResult);
    CHECK(FindTarget(capture, rhi::GraphicsCaptureTargetRole::EditorCompositor).IsAvailable == true);
    note(QStringLiteral("disconnected game at arming"), {});
    requireViewportPresents(beforeStop);

    // 4. A second Play replaces the player under the same name. The earlier selection is refused when Capture arms
    // it, and a fresh selection captures the new player.
    const GraphicsCaptureTargetOption second = playInViewport();
    CHECK(second.ProducerIdentity != first.ProducerIdentity);
    CHECK(second.Label.contains(QLatin1String(PLAYER_NAME)) == true);
    // The author's choice is kept as chosen, so Capture names the replacement rather than capturing it.
    CHECK(capture.GetSelectedTarget().ProducerIdentity == first.ProducerIdentity);
    CHECK(capture.Capture() == false);
    CHECK(capture.GetStatus().contains(QStringLiteral("was replaced after you selected it")) == true);
    note(QStringLiteral("replaced game at arming"), {});
    ChooseTarget(*targetList, second);
    const QJsonObject secondManifest = captureChosen();
    CHECK(static_cast<foundation::uint64>(secondManifest.value(QStringLiteral("producerIdentity")).toInteger()) ==
          second.ProducerIdentity);
    CHECK(secondManifest.value(QStringLiteral("world")).toString() == relativeWorld);
    note(QStringLiteral("replacement player"), DescribeManifest(secondManifest, capture.GetLastResult().Manifest));
    const QString secondManifestPath = capture.GetLastResult().Manifest;

    // 5. Play stops while a capture of the game is pending: the capture keeps its game or ends with a reason.
    REQUIRE(capture.Capture() == true);
    const Presented beforePendingStop = markPresented();
    stop->click();
    const bool isPendingComplete = awaitCapture(CAPTURE_WAIT_MILLISECONDS);
    if (isPendingComplete == true)
    {
        const QJsonObject manifest = ReadManifest(capture.GetLastResult().Manifest);
        CHECK(static_cast<foundation::uint64>(manifest.value(QStringLiteral("producerIdentity")).toInteger()) ==
              second.ProducerIdentity);
        note(QStringLiteral("capture pending when Play stopped"),
             DescribeManifest(manifest, capture.GetLastResult().Manifest));
    }
    else
    {
        CHECK(capture.GetStatus().isEmpty() == false);
        CHECK(capture.GetLastResult().Manifest == secondManifestPath);
        note(QStringLiteral("capture pending when Play stopped"),
             {{QStringLiteral("state"), static_cast<int>(capture.GetState())}});
    }
    REQUIRE(
        QTest::qWaitFor([&] { return controller.State().OperationPhase == Phase::Idle && play->isEnabled() == true; },
                        PLAY_WAIT_MILLISECONDS) == true);
    requireViewportPresents(beforePendingStop);

    // 6. The standalone fallback plays the World in its own window and captures it there.
    captureStandalone();

    const QString output = qEnvironmentVariable("LUDUS_PLAY_CAPTURE_OUTPUT");
    if (output.isEmpty() == false)
    {
        QFile file(output);
        REQUIRE(file.open(QIODevice::WriteOnly) == true);
        const QByteArray bytes = QJsonDocument(record).toJson();
        REQUIRE(file.write(bytes) == bytes.size());
    }
    WARN("G4 acceptance run: first player " << firstManifestPath.toStdString() << ", replacement "
                                            << secondManifestPath.toStdString());
    world->StopPreview();
#endif
}
} // namespace

TEST_CASE("G4 acceptance: capture the World viewport, built-in Play, the compositor and the standalone fallback",
          "[editor][play][graphics-capture][.play-hosted-capture]")
{
    RunPlayCapture(false);
}

TEST_CASE("Capture the selected World and Play from the same fixed spawn", "[editor][play][.missing-mesh-capture]")
{
    RunPlayCapture(true);
}
} // namespace ludus::editor::tests
