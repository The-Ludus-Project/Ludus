// Time from Play to the first frame the author controls, through the real Play path: the editor's waits and spawn
// check, the editor_tool.py PlayWorld job, the editor's --prepare-world and the first-person player. The first Play
// of the case is cold for this editor session: it opens the Starting World, starts its viewport and starts a new
// player. The next Plays repeat it in the same session. macOS's shared Metal shader cache and the file cache are left
// as they are. See docs/architecture/playable-world-workflow.md#measure-play-start-up.

#include "internal/controller.h"
#include "internal/document_well.h"
#include "internal/main_window.h"
#include "internal/play_progress.h"
#include "internal/play_start.h"
#include "internal/render_graph_preview.h"
#include "internal/renderer_workspace.h"
#include "internal/world_workspace.h"

#include <ludus/foundation/base/core.h>

#include <QAction>
#include <QCryptographicHash>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QList>
#include <QProcess>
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
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
/// How long the World open case watches the editor when LUDUS_WORLD_OPEN_TIMING_SECONDS is unset, in seconds: long
/// enough for a large World's ray scene to prepare (Sponza's BVH alone takes 4 to 12 s on this Mac).
constexpr int DEFAULT_WORLD_OPEN_SECONDS = 60;
/// How often the World open case returns to its event-loop poll, in milliseconds.
constexpr int WORLD_OPEN_POLL_MILLISECONDS = 2;
/// Bound on a project open, in milliseconds.
constexpr int WORLD_OPEN_PROJECT_MILLISECONDS = 120'000;
/// Bound on building a restored project graph before the World opens, in milliseconds.
constexpr int WORLD_OPEN_GRAPH_BUILD_MILLISECONDS = 600'000;
/// Event-loop gaps the World open case lists in its timeline, in milliseconds.
constexpr foundation::int64 WORLD_OPEN_REPORTED_STALL_MILLISECONDS = 250;
/// How much of the end of Output a failed World open shows.
constexpr qsizetype WORLD_OPEN_OUTPUT_CHARACTERS = 4000;
#endif
} // namespace

TEST_CASE("A cold World open keeps the editor's event loop responsive while its viewport prepares",
          "[editor][world][.world-open-timing]")
{
#if !defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    SKIP("Needs the editor's native GPU preview.");
#else
    // Opening a World prepares its viewport graph's scene. A large World's ray scene and BVH take seconds of CPU;
    // that work must not run on the GUI thread. The case opens the World the way the Project Explorer does, then
    // reports the longest time the event loop went without returning to this poll.
    const QString project = qEnvironmentVariable("LUDUS_WORLD_OPEN_TIMING_PROJECT");
    const QString relativeWorld = qEnvironmentVariable("LUDUS_WORLD_OPEN_TIMING_WORLD");
    if (project.isEmpty() == true || relativeWorld.isEmpty() == true)
    {
        SKIP("Set LUDUS_WORLD_OPEN_TIMING_PROJECT to a copy of a project and LUDUS_WORLD_OPEN_TIMING_WORLD to one "
             "of its Worlds.");
    }
    bool isSecondsValid = false;
    const int requestedSeconds = qEnvironmentVariableIntValue("LUDUS_WORLD_OPEN_TIMING_SECONDS", &isSecondsValid);
    const int seconds = isSecondsValid == true && requestedSeconds > 0 ? requestedSeconds : DEFAULT_WORLD_OPEN_SECONDS;
    const QString root = QFileInfo(project).canonicalFilePath();
    const QString descriptor = QDir(root).filePath(QStringLiteral("ludus.project.json"));
    REQUIRE(QFileInfo(descriptor).isFile() == true);
    ToolingPaths tooling;
    tooling.PythonPath = QStringLiteral(LUDUS_TEST_PYTHON);
    tooling.AdapterPath = QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT "/scripts/python/editor_tool.py");
    tooling.ToolingRoot = QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT);
    QTemporaryDir settings;
    REQUIRE(settings.isValid() == true);
    // A saved editor state (~/Library/Preferences/Ludus/Editor/projects/<key>.json) selects the project's viewport
    // graph and World cameras, as when the author reopens the project; without it the built-in renderer draws.
    const QString savedState = qEnvironmentVariable("LUDUS_WORLD_OPEN_TIMING_EDITOR_STATE");
    if (savedState.isEmpty() == false)
    {
        QFile source(savedState);
        REQUIRE(source.open(QIODevice::ReadOnly) == true);
        const QJsonObject saved = QJsonDocument::fromJson(source.readAll()).object();
        REQUIRE(saved.contains(QStringLiteral("version")) == true);
        // The case opens its World itself; the session's last World would still be opening.
        QJsonObject session = saved.value(QStringLiteral("world")).toObject();
        session.remove(QStringLiteral("world"));
        const QJsonObject restored{{QStringLiteral("version"), saved.value(QStringLiteral("version"))},
                                   {QStringLiteral("qtVersion"), QString::fromLatin1(qVersion())},
                                   {QStringLiteral("root"), root},
                                   {QStringLiteral("world"), session},
                                   {QStringLiteral("renderer"), saved.value(QStringLiteral("renderer"))}};
        const QString key =
            QString::fromLatin1(QCryptographicHash::hash(root.toUtf8(), QCryptographicHash::Sha256).toHex());
        REQUIRE(QDir(settings.path()).mkpath(QStringLiteral("projects")) == true);
        QFile state(settings.filePath(QStringLiteral("projects/%1.json").arg(key)));
        REQUIRE(state.open(QIODevice::WriteOnly) == true);
        REQUIRE(state.write(QJsonDocument(restored).toJson()) > 0);
    }
    EditorController controller(tooling, nullptr, settings.filePath(QStringLiteral("recent.json")));
    MainWindow window(&controller, nullptr, settings.filePath(QStringLiteral("workspace.json")));
    window.show();
    controller.OpenProject(descriptor);
    REQUIRE(QTest::qWaitFor(
                [&] {
                    return controller.State().OperationPhase == Phase::Idle &&
                           controller.State().Result.Kind != Outcome::None;
                },
                WORLD_OPEN_PROJECT_MILLISECONDS) == true);
    WorldWorkspace* world = window.findChild<WorldWorkspace*>();
    RendererWorkspace* renderer = window.findChild<RendererWorkspace*>();
    QLabel* status = window.findChild<QLabel*>(QStringLiteral("workspaceStatus"));
    REQUIRE(world != nullptr);
    REQUIRE(renderer != nullptr);
    REQUIRE(status != nullptr);

    if (savedState.isEmpty() == false &&
        renderer->GetSourceViewState().value(QStringLiteral("builtIn")).toBool() == false)
    {
        // A project graph previews its build output: build it before the clock starts, as the author's last
        // Build & Preview did, so the timing covers only the World's own preparation.
        REQUIRE(QTest::qWaitFor([&] { return renderer->CanBuild() == true; }, WORLD_OPEN_PROJECT_MILLISECONDS) == true);
        REQUIRE(renderer->BuildAndPreview() == true);
        REQUIRE(QTest::qWaitFor([&] { return renderer->CanBuild() == true; }, WORLD_OPEN_GRAPH_BUILD_MILLISECONDS) ==
                true);
        WARN("Graph " << QJsonDocument(renderer->GetSourceViewState()).toJson(QJsonDocument::Compact).toStdString()
                      << " built: " << renderer->GetStatusText().toStdString());
    }
    INFO("Project result: " << controller.State().Result.Message.toStdString()
                            << "\nStatus: " << status->text().toStdString() << "\nOutput ends:\n"
                            << controller.Log().Text().right(WORLD_OPEN_OUTPUT_CHARACTERS).toStdString());
    QElapsedTimer clock;
    clock.start();
    static_cast<void>(window.GetDocumentWell().OpenDocument(world));
    REQUIRE(world->Open(QDir(root).filePath(relativeWorld)) == true);
    const foundation::int64 opened = clock.elapsed();
    foundation::int64 longestStall = 0;
    foundation::int64 longestStallEnd = 0;
    foundation::int64 previousPoll = clock.elapsed();
    foundation::int64 settled = -1;
    foundation::int64 firstFrame = -1;
    // Each graph status the viewport showed and when it appeared, to place the stalls in its preparation.
    QString statusLog;
    QString lastStatus;
    while (clock.elapsed() < foundation::int64{seconds} * 1000)
    {
        const foundation::int64 now = clock.elapsed();
        if (now - previousPoll > longestStall)
        {
            longestStall = now - previousPoll;
            longestStallEnd = now;
        }
        if (now - previousPoll > WORLD_OPEN_REPORTED_STALL_MILLISECONDS)
        {
            statusLog += QStringLiteral("\n  %1 ms: stall of %2 ms").arg(now).arg(now - previousPoll);
        }
        previousPoll = now;
        const RenderGraphPreview* previewOrNull = renderer->GetPreviewOrNull();
        const QString graphStatus = previewOrNull != nullptr ? previewOrNull->GetStatus() : QString{};
        if (graphStatus != lastStatus)
        {
            statusLog += QStringLiteral("\n  %1 ms: %2").arg(now).arg(graphStatus);
            lastStatus = graphStatus;
        }
        if (firstFrame < 0 && previewOrNull != nullptr && previewOrNull->GetPresentedGeneration() != 0)
        {
            firstFrame = now;
        }
        if (settled < 0 && world->CanSave() == true && previewOrNull != nullptr &&
            previewOrNull->HasPendingWork() == false)
        {
            settled = now;
        }
        QTest::qWait(WORLD_OPEN_POLL_MILLISECONDS);
    }
    const RenderGraphPreview* previewOrNull = renderer->GetPreviewOrNull();
    WARN("World open " << relativeWorld.toStdString() << ": Open returned after " << opened
                       << " ms, first frame presented at " << firstFrame << " ms, viewport settled at " << settled
                       << " ms, longest editor stall " << longestStall << " ms ending at " << longestStallEnd
                       << " ms; graph status: "
                       << (previewOrNull != nullptr ? previewOrNull->GetStatus().toStdString() : std::string{})
                       << "; workspace status: " << status->text().toStdString()
                       << "\nTimeline:" << statusLog.toStdString());
    world->StopPreview();
#endif
}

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

    const QString ambience = qEnvironmentVariable("LUDUS_PLAY_AMBIENCE_CUE");
    const QString startMessage = QStringLiteral("Started stereo ambience %1.").arg(ambience);
    constexpr int LISTEN_MILLISECONDS = 3000;
    QJsonArray report;
    for (int run = 0; run < runs; ++run)
    {
        if (ambience.isEmpty() == false)
        {
            controller.ClearOutput();
        }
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

        if (ambience.isEmpty() == false)
        {
            REQUIRE(QTest::qWaitFor([&] { return controller.Log().Text().contains(startMessage); },
                                    PLAY_WAIT_MILLISECONDS) == true);
            QTest::qWait(LISTEN_MILLISECONDS);
            const QString log = controller.Log().Text();
            REQUIRE(log.count(startMessage) == 1);
            REQUIRE(log.contains(QStringLiteral("World ready.")) == true);
            CHECK(log.indexOf(startMessage) > log.indexOf(QStringLiteral("World ready.")));
            CHECK(notice->GetStage() == PlayProgressStage::Controllable);
        }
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
    if (ambience.isEmpty() == false)
    {
        QTemporaryDir package;
        REQUIRE(package.isValid() == true);
        const QString snapshot = package.filePath(QStringLiteral("world.luplay"));
        QProcess prepare;
        prepare.start(QStringLiteral(LUDUS_EDITOR_EXECUTABLE),
                      {QStringLiteral("--prepare-world"), root, relativeWorld, QStringLiteral("raster"), snapshot});
        REQUIRE(prepare.waitForFinished(PLAY_WAIT_MILLISECONDS) == true);
        REQUIRE(prepare.exitCode() == 0);
        QProcess standalone;
        standalone.setWorkingDirectory(package.path());
        standalone.start(QStringLiteral(LUDUS_FIRST_PERSON_PLAYER), {snapshot, spawn});
        QByteArray log;
        REQUIRE(QTest::qWaitFor(
                    [&] {
                        log += standalone.readAllStandardOutput();
                        return log.contains(startMessage.toUtf8()) == true ||
                               standalone.state() == QProcess::NotRunning;
                    },
                    PLAY_WAIT_MILLISECONDS) == true);
        REQUIRE(standalone.state() == QProcess::Running);
        QTest::qWait(LISTEN_MILLISECONDS);
        standalone.terminate();
        REQUIRE(standalone.waitForFinished(PLAY_WAIT_MILLISECONDS) == true);
        log += standalone.readAllStandardOutput();
        INFO(standalone.readAllStandardError().toStdString());
        CHECK(standalone.exitCode() == 0);
        CHECK(log.count(startMessage.toUtf8()) == 1);
        REQUIRE(log.contains("World ready.") == true);
        CHECK(log.indexOf(startMessage.toUtf8()) > log.indexOf("World ready."));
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
