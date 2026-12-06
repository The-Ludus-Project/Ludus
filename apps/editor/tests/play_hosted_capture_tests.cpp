// Frame capture of built-in Play in the viewport (graphics debugging G4), end to end: the editor's Play path runs the
// first-person player in the World viewport, the Frame capture group lists it from its answer and the player captures
// its own frame. A second Play then replaces the player: the earlier selection is refused when Capture arms it, and a
// fresh selection captures the new player. See docs/architecture/graphics-debugging.md,
// "Editor, hosted game and SDK workflow".

#include "internal/controller.h"
#include "internal/graphics_capture_controller.h"
#include "internal/graphics_capture_panel.h"
#include "internal/main_window.h"
#include "internal/play_progress.h"
#include "internal/play_start.h"
#include "internal/world_workspace.h"

#include <ludus/foundation/base/core.h>

#include <ludus/graphics/rhi/graphics_capture.h>

#include <QAction>
#include <QComboBox>
#include <QDir>
#include <QFile>
#include <QFileInfo>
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
/// One capture, including Metal's trace finalization.
constexpr int CAPTURE_WAIT_MILLISECONDS = 120'000;
/// How much of the end of Output a failed step shows.
constexpr qsizetype OUTPUT_SHOWN_CHARACTERS = 4000;
/// The name the first-person player gives its captures (PLAYER_PRODUCER_NAME in apps/first_person_player).
constexpr const char* PLAYER_NAME = "First-person player";

/// The game playing in the viewport as the Frame capture group lists it; role Unspecified when none is.
GraphicsCaptureTargetOption FindHostedTarget(const GraphicsCaptureController& capture)
{
    for (const GraphicsCaptureTargetOption& target : capture.GetTargets())
    {
        if (target.Role == rhi::GraphicsCaptureTargetRole::HostedProducer)
        {
            return target;
        }
    }
    return {};
}

/// True once the listed game has answered whether it can capture.
bool HasHostedAnswer(const GraphicsCaptureController& capture)
{
    const GraphicsCaptureTargetOption target = FindHostedTarget(capture);
    return target.Role == rhi::GraphicsCaptureTargetRole::HostedProducer && target.ProducerIdentity != 0 &&
           target.Capability.contains(QStringLiteral("asking the game")) == false;
}

/// Picks a target in the Frame capture group's list, as an author does; the panel keeps that choice.
void ChooseTarget(QComboBox& inoutList, const GraphicsCaptureTargetOption& target)
{
    const int index = inoutList.findText(target.Label);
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
#endif
} // namespace

TEST_CASE("Built-in Play in the viewport captures the player's own frame and refuses a replaced player",
          "[editor][play][graphics-capture][.play-hosted-capture]")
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
        const GraphicsCaptureTargetOption target = FindHostedTarget(capture);
        INFO("Target: " << target.Label.toStdString() << "\nCapability: " << target.Capability.toStdString()
                        << "\nReason: " << target.Reason.toStdString());
        // The player answers capture requests itself, so the target is ready rather than "no capture support".
        REQUIRE(target.IsAvailable == true);
        CHECK(target.Label.contains(QLatin1String(PLAYER_NAME)) == true);
        return target;
    };
    // Captures the selected target and returns the published manifest.
    const auto captureSelected = [&]() {
        const bool isArmed = capture.Capture();
        INFO(describe() << "\nSelected: " << capture.GetSelectedTarget().Label.toStdString() << " generation "
                        << capture.GetSelectedTarget().SurfaceGeneration
                        << "\nListed: " << FindHostedTarget(capture).Label.toStdString() << " generation "
                        << FindHostedTarget(capture).SurfaceGeneration);
        REQUIRE(isArmed == true);
        const bool hasEnded = QTest::qWaitFor([&] { return capture.IsBusy() == false; }, CAPTURE_WAIT_MILLISECONDS);
        INFO(describe());
        REQUIRE(hasEnded == true);
        REQUIRE(capture.GetState() == GraphicsCaptureControlState::Complete);
        const GraphicsCaptureResult& result = capture.GetLastResult();
        CHECK(QFileInfo::exists(result.Artifact) == true);
        return ReadManifest(result.Manifest);
    };
    const auto stopPlay = [&]() {
        stop->click();
        REQUIRE(QTest::qWaitFor(
                    [&] {
                        return controller.State().OperationPhase == Phase::Idle && play->isEnabled() == true &&
                               notice->GetStage() == PlayProgressStage::Hidden;
                    },
                    PLAY_WAIT_MILLISECONDS) == true);
        REQUIRE(QTest::qWaitFor([world] { return world->PreviewRunning(); }, PLAY_WAIT_MILLISECONDS) == true);
    };

    const GraphicsCaptureTargetOption first = playInViewport();
    ChooseTarget(*targetList, first);
    const QJsonObject firstManifest = captureSelected();
    // The manifest names the player and the Present that carried the captured frame.
    CHECK(firstManifest.value(QStringLiteral("targetRole")).toString() == QStringLiteral("HostedProducer"));
    CHECK(firstManifest.value(QStringLiteral("targetName")).toString().contains(QLatin1String(PLAYER_NAME)) == true);
    CHECK(static_cast<foundation::uint64>(firstManifest.value(QStringLiteral("producerIdentity")).toInteger()) ==
          first.ProducerIdentity);
    // The player names the World it plays as the editor does, by its project-relative path.
    CHECK(firstManifest.value(QStringLiteral("world")).toString() == relativeWorld);
    CHECK(firstManifest.value(QStringLiteral("hostedGeneration")).toInteger() > 0);
    CHECK(static_cast<foundation::uint64>(firstManifest.value(QStringLiteral("hostedSequence")).toInteger()) ==
          capture.GetLastResult().HostedSequence);
    CHECK(capture.GetLastResult().HostedSequence > 0);
    const QString firstManifestPath = capture.GetLastResult().Manifest;
    stopPlay();

    // The next Play starts a new player. The earlier selection is refused when Capture arms it, never redirected.
    const GraphicsCaptureTargetOption second = playInViewport();
    CHECK(second.ProducerIdentity != first.ProducerIdentity);
    CHECK(capture.Capture() == false);
    CHECK(capture.GetStatus().contains(QStringLiteral("was replaced after you selected it")) == true);
    CHECK(capture.GetLastResult().Manifest == firstManifestPath);
    ChooseTarget(*targetList, second);
    const QJsonObject secondManifest = captureSelected();
    CHECK(static_cast<foundation::uint64>(secondManifest.value(QStringLiteral("producerIdentity")).toInteger()) ==
          second.ProducerIdentity);
    WARN("Captured the built-in player in the viewport: process " << first.ProducerIdentity << " then "
                                                                  << second.ProducerIdentity << ", last manifest "
                                                                  << capture.GetLastResult().Manifest.toStdString());
    stopPlay();
    world->StopPreview();
#endif
}
} // namespace ludus::editor::tests
