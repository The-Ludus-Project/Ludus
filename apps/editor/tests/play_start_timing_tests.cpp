// Time from Play to the first frame the author controls, through the real Play path: the editor's waits and spawn
// check, the editor_tool.py PlayWorld job, the editor's --prepare-world and the first-person player. The first Play
// of the case is cold for this editor session: it opens the Starting World, starts its viewport and starts a new
// player. The next Plays repeat it in the same session. macOS's shared Metal shader cache and the file cache are left
// as they are. See docs/architecture/playable-world-workflow.md#measure-play-start-up.

#include "internal/controller.h"
#include "internal/main_window.h"
#include "internal/play_progress.h"
#include "internal/play_start.h"
#include "internal/world_workspace.h"

#include <ludus/foundation/base/core.h>

#include <QAction>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QList>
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
/// Bounds that only decide when a hung project open or Play fails; Sponza's first Play takes tens of seconds.
constexpr int PROJECT_WAIT_MILLISECONDS = 120'000;
constexpr int PLAY_WAIT_MILLISECONDS = 600'000;
/// How often the case looks at the Play notice, in milliseconds.
constexpr int POLL_MILLISECONDS = 2;
/// How much of the end of Output a failed Play shows.
constexpr qsizetype OUTPUT_SHOWN_CHARACTERS = 4000;
/// Plays when LUDUS_PLAY_TIMING_RUNS is unset: one cold, then two warm.
constexpr int DEFAULT_RUNS = 3;

const char* GetStageName(PlayProgressStage stage)
{
    switch (stage)
    {
        case PlayProgressStage::Hidden:
            return "hidden";
        case PlayProgressStage::SavingWorld:
            return "saving";
        case PlayProgressStage::WaitingForViewport:
            return "viewport";
        case PlayProgressStage::CheckingSpawn:
            return "spawnCheck";
        case PlayProgressStage::PreparingWorld:
            return "snapshot";
        case PlayProgressStage::StartingPlayer:
            return "player";
        case PlayProgressStage::WaitingForFirstFrame:
            return "firstFrame";
        case PlayProgressStage::Controllable:
            return "controllable";
    }
    return "unknown";
}

/// Milliseconds after Play at which the notice first showed each stage, in the order shown.
struct StageTime
{
    PlayProgressStage Stage = PlayProgressStage::Hidden;
    foundation::int64 Milliseconds = 0;
};
#endif
} // namespace

TEST_CASE("Play start-up time from Play to the first controllable frame, cold then warm",
          "[editor][play][.play-start-timing]")
{
#if !defined(LUDUS_FIRST_PERSON_PLAYER) || !defined(LUDUS_EDITOR_EXECUTABLE)
    SKIP("Needs the macOS Metal first-person player and the editor.");
#else
    // A disposable copy of a project: the case writes its ludus.start.json.
    const QString project = qEnvironmentVariable("LUDUS_PLAY_TIMING_PROJECT");
    const QString relativeWorld = qEnvironmentVariable("LUDUS_PLAY_TIMING_WORLD");
    const QString spawn = qEnvironmentVariable("LUDUS_PLAY_TIMING_SPAWN");
    if (project.isEmpty() == true || relativeWorld.isEmpty() == true || spawn.isEmpty() == true)
    {
        SKIP("Set LUDUS_PLAY_TIMING_PROJECT to a copy of a project, LUDUS_PLAY_TIMING_WORLD to its Starting World and "
             "LUDUS_PLAY_TIMING_SPAWN to a First Person Player key.");
    }
    if (QFileInfo(QStringLiteral(LUDUS_EDITOR_EXECUTABLE)).isExecutable() == false)
    {
        SKIP("Build ludus_editor: the Play job prepares the World with its --prepare-world.");
    }
    const bool isInViewport = qEnvironmentVariable("LUDUS_PLAY_TIMING_MODE") != QStringLiteral("window");
    bool isRunsValid = false;
    const int requestedRuns = qEnvironmentVariableIntValue("LUDUS_PLAY_TIMING_RUNS", &isRunsValid);
    const int runs = isRunsValid == true && requestedRuns > 0 ? requestedRuns : DEFAULT_RUNS;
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
    QLabel* status = window.findChild<QLabel*>(QStringLiteral("workspaceStatus"));
    REQUIRE(play != nullptr);
    REQUIRE(world != nullptr);
    REQUIRE(notice != nullptr);
    REQUIRE(status != nullptr);
    QPushButton* stop = notice->findChild<QPushButton*>(QStringLiteral("playProgressStop"));
    REQUIRE(stop != nullptr);
    // The project's setup check runs when it opens; Play waits for it like an author would.
    REQUIRE(QTest::qWaitFor(
                [&] {
                    return play->isEnabled() == true && controller.State().OperationPhase == Phase::Idle &&
                           controller.State().Result.Kind != Outcome::None;
                },
                PROJECT_WAIT_MILLISECONDS) == true);
    const PlayMode previousMode = world->GetPlayMode();
    world->SetPlayMode(isInViewport == true ? PlayMode::InViewport : PlayMode::SeparateWindow);
    const QScopeGuard restoreMode([world, previousMode]() { world->SetPlayMode(previousMode); });

    QJsonArray report;
    for (int run = 0; run < runs; ++run)
    {
        INFO((run == 0 ? "Cold Play" : "Warm Play ") << run);
        QList<StageTime> stages;
        QElapsedTimer clock;
        clock.start();
        play->trigger();
        // The longest the editor's event loop went without returning to this poll: a stall the author sees as a
        // frozen editor, and one that delays every reply the Play job and player wait for.
        foundation::int64 longestStall = 0;
        foundation::int64 previousPoll = clock.elapsed();
        while (notice->GetStage() != PlayProgressStage::Controllable && clock.elapsed() < PLAY_WAIT_MILLISECONDS)
        {
            longestStall = qMax(longestStall, clock.elapsed() - previousPoll);
            previousPoll = clock.elapsed();
            const PlayProgressStage stage = notice->GetStage();
            if (stage != PlayProgressStage::Hidden && (stages.isEmpty() == true || stages.back().Stage != stage))
            {
                stages.append({ .Stage = stage, .Milliseconds = clock.elapsed() });
            }
            if (stage == PlayProgressStage::Hidden && stages.isEmpty() == false)
            {
                break;
            }
            QTest::qWait(POLL_MILLISECONDS);
        }
        const foundation::int64 total = clock.elapsed();
        INFO("Longest editor stall: " << longestStall << " ms\nStatus: " << status->text().toStdString()
                                      << "\nLast result: " << controller.State().Result.Message.toStdString()
                                      << "\nOutput ends:\n"
                                      << controller.Log().Text().right(OUTPUT_SHOWN_CHARACTERS).toStdString());
        REQUIRE(notice->GetStage() == PlayProgressStage::Controllable);
        QJsonObject record{
            {QStringLiteral("run"), run},
            {QStringLiteral("kind"), run == 0 ? QStringLiteral("cold") : QStringLiteral("warm")},
            {QStringLiteral("world"), relativeWorld},
            {QStringLiteral("mode"), isInViewport == true ? QStringLiteral("viewport") : QStringLiteral("window")},
            {QStringLiteral("controllableMilliseconds"), total},
            {QStringLiteral("longestStallMilliseconds"), longestStall}};
        QJsonObject stageStarts;
        QString line;
        for (const StageTime& stage : stages)
        {
            stageStarts.insert(QString::fromLatin1(GetStageName(stage.Stage)), stage.Milliseconds);
            line +=
                QStringLiteral(" %1@%2").arg(QString::fromLatin1(GetStageName(stage.Stage))).arg(stage.Milliseconds);
        }
        record.insert(QStringLiteral("stageStartMilliseconds"), stageStarts);
        report.append(record);
        WARN("Play start-up " << (run == 0 ? "cold" : "warm") << " " << relativeWorld.toStdString() << ": controllable "
                              << total << " ms, longest editor stall " << longestStall << " ms;" << line.toStdString());

        stop->click();
        REQUIRE(QTest::qWaitFor(
                    [&] {
                        return controller.State().OperationPhase == Phase::Idle && play->isEnabled() == true &&
                               notice->GetStage() == PlayProgressStage::Hidden;
                    },
                    PLAY_WAIT_MILLISECONDS) == true);
        // The next Play starts from a running World viewport, as an author's repeated Play does.
        REQUIRE(QTest::qWaitFor([world] { return world->PreviewRunning(); }, PLAY_WAIT_MILLISECONDS) == true);
    }
    const QString output = qEnvironmentVariable("LUDUS_PLAY_TIMING_OUTPUT");
    if (output.isEmpty() == false)
    {
        QFile file(output);
        REQUIRE(file.open(QIODevice::WriteOnly) == true);
        const QByteArray bytes = QJsonDocument(report).toJson();
        REQUIRE(file.write(bytes) == bytes.size());
    }
    world->StopPreview();
#endif
}
} // namespace ludus::editor::tests
