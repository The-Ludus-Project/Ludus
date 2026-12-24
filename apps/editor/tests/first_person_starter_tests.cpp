// The First Person project template from creation to the first controllable frame: the project is created with the
// command New Project uses, opened in a workspace nobody has arranged, and played with the toolbar's Play action.

#include "internal/controller.h"
#include "internal/document_well.h"
#include "internal/main_window.h"
#include "internal/play_progress.h"
#include "internal/world_workspace.h"

#include <ludus/foundation/base/core.h>

#include <QAction>
#include <QApplication>
#include <QDir>
#include <QFileInfo>
#include <QImage>
#include <QPixmap>
#include <QProcess>
#include <QQuickWindow>
#include <QTemporaryDir>
#include <QTest>
#include <QWindow>

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>

namespace ludus::editor::tests
{
TEST_CASE("A new First Person project opens its room and Play reaches a controllable frame",
          "[editor][play][first-person-starter][.play-native]")
{
#if !defined(Q_OS_MACOS) || !defined(LUDUS_FIRST_PERSON_PLAYER) || !defined(LUDUS_EDITOR_EXECUTABLE)
    SKIP("Needs macOS, the Metal first-person player and the editor executable.");
#else
    /// The bound only decides when a hung creation, preparation or launch fails.
    constexpr int WAIT_MILLISECONDS = 180'000;
    QTemporaryDir directory;
    REQUIRE(directory.isValid() == true);
    const QString root = QDir(QFileInfo(directory.path()).canonicalFilePath()).filePath(QStringLiteral("Walk"));
    QProcess creation;
    creation.setProcessChannelMode(QProcess::MergedChannels);
    creation.setWorkingDirectory(QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT "/scripts/python"));
    creation.start(QStringLiteral(LUDUS_TEST_PYTHON),
                   {QStringLiteral("-m"),
                    QStringLiteral("ludus_tools"),
                    QStringLiteral("project"),
                    QStringLiteral("create"),
                    root,
                    QStringLiteral("--name"),
                    QStringLiteral("Walk"),
                    QStringLiteral("--template"),
                    QStringLiteral("first-person"),
                    QStringLiteral("--engine"),
                    QStringLiteral("0.1.0")});
    REQUIRE(creation.waitForFinished(WAIT_MILLISECONDS) == true);
    INFO(creation.readAll().toStdString());
    REQUIRE(creation.exitCode() == 0);

    ToolingPaths tooling;
    tooling.PythonPath = QStringLiteral(LUDUS_TEST_PYTHON);
    tooling.AdapterPath = QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT "/scripts/python/editor_tool.py");
    tooling.ToolingRoot = QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT);
    tooling.BuiltInPlayerPath = QStringLiteral(LUDUS_FIRST_PERSON_PLAYER);
    tooling.EditorExecutablePath = QStringLiteral(LUDUS_EDITOR_EXECUTABLE);
    EditorController controller(tooling, nullptr, directory.filePath(QStringLiteral("recent.json")));
    MainWindow window(&controller, nullptr, directory.filePath(QStringLiteral("workspace.json")));
    window.resize(1280, 800);
    window.show();
    REQUIRE(QTest::qWaitForWindowExposed(&window) == true);
    controller.OpenProject(QDir(root).filePath(QStringLiteral("ludus.project.json")));
    QApplication::processEvents();

    // The author sees the room without opening a file.
    WorldWorkspace* worldOrNull = window.findChild<WorldWorkspace*>();
    REQUIRE(worldOrNull != nullptr);
    CHECK(window.GetDocumentWell().GetActiveDocumentOrNull() == worldOrNull);
    REQUIRE(worldOrNull->Path().startsWith(root) == true);
    REQUIRE(QTest::qWaitFor([worldOrNull]() { return worldOrNull->IsPlayViewportReady() == true; },
                            WAIT_MILLISECONDS) == true);

    const QString capture = qEnvironmentVariable("LUDUS_EDITOR_FIRST_PERSON_CAPTURE");
    if (capture.isEmpty() == false)
    {
        CHECK(window.grab().save(capture + QStringLiteral("-world.png")) == true);
    }

    // Play needs no setup: the template saved its Starting World and spawn.
    worldOrNull->SetPlayMode(PlayMode::InViewport);
    QAction* playOrNull = window.findChild<QAction*>(QStringLiteral("play.start"));
    PlayProgressNotice* noticeOrNull = window.findChild<PlayProgressNotice*>();
    REQUIRE(playOrNull != nullptr);
    REQUIRE(noticeOrNull != nullptr);
    REQUIRE(QTest::qWaitFor(
                [&controller, playOrNull]() {
                    return controller.State().OperationPhase == Phase::Idle && playOrNull->isEnabled() == true;
                },
                WAIT_MILLISECONDS) == true);
    playOrNull->trigger();
    // A refused or failed Play hides the notice; report that at once instead of waiting for the bound.
    REQUIRE(QTest::qWaitFor([noticeOrNull]() { return noticeOrNull->GetStage() != PlayProgressStage::Hidden; },
                            WAIT_MILLISECONDS) == true);
    CHECK(QTest::qWaitFor(
              [noticeOrNull]() {
                  const PlayProgressStage stage = noticeOrNull->GetStage();
                  return stage == PlayProgressStage::Controllable || stage == PlayProgressStage::Hidden;
              },
              WAIT_MILLISECONDS) == true);
    INFO("Play status: " << controller.PlayState().Message.toStdString()
                         << "\nLast result: " << controller.State().Result.Message.toStdString());
    REQUIRE(noticeOrNull->GetStage() == PlayProgressStage::Controllable);
    CHECK(worldOrNull->IsPlayingInViewport() == true);

    if (capture.isEmpty() == false)
    {
        constexpr int SETTLE_MILLISECONDS = 1000;
        QTest::qWait(SETTLE_MILLISECONDS);
        CHECK(window.grab().save(capture + QStringLiteral("-window.png")) == true);
        for (QWindow* const candidate : QApplication::allWindows())
        {
            QQuickWindow* quickOrNull = qobject_cast<QQuickWindow*>(candidate);
            if (quickOrNull != nullptr && quickOrNull->isVisible() == true)
            {
                CHECK(quickOrNull->grabWindow().save(capture + QStringLiteral("-player.png")) == true);
            }
        }
    }
    worldOrNull->RequestPlayClose();
    CHECK(QTest::qWaitFor([worldOrNull]() { return worldOrNull->IsPlayingInViewport() == false; }, WAIT_MILLISECONDS) ==
          true);
    worldOrNull->StopPreview();
#endif
}
} // namespace ludus::editor::tests
