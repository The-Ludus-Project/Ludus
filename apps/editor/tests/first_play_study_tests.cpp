// First-Play walkthroughs, docs/architecture/playable-world-workflow.md#first-play-fixture-world.
// The optional reference and the controlled preparation delay live only in the study harness.
#include "design_tokens.h"
#include "internal/controller.h"
#include "internal/document_well.h"
#include "internal/main_window.h"
#include "internal/play_progress.h"
#include "internal/play_start.h"
#include "internal/play_viewport_source.h"
#include "internal/playable_world.h"
#include "internal/preview_viewport.h"
#include "internal/render_preview.h"
#include "internal/render_scene.h"
#include "internal/world_document.h"
#include "internal/world_workspace.h"

#include <ludus/foundation/base/core.h>
#include <ludus/foundation/math/vector.hpp>

#include <QAbstractButton>
#include <QAction>
#include <QApplication>
#include <QColor>
#include <QComboBox>
#include <QDialog>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QFocusEvent>
#include <QImage>
#include <QJsonObject>
#include <QKeyEvent>
#include <QLabel>
#include <QMessageBox>
#include <QPixmap>
#include <QPushButton>
#include <QRegularExpression>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>
#include <QVBoxLayout>

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>

namespace ludus::editor::tests
{
namespace
{
using namespace Qt::StringLiterals;

struct ControlsTrial
{
    QPushButton* Toggle;
    QLabel* Reference;
};

ControlsTrial AddControlsTrial(PlayProgressNotice& inoutNotice)
{
    QWidget* panel = new QWidget(&inoutNotice);
    QVBoxLayout* layout = new QVBoxLayout(panel);
    layout->setContentsMargins(design::SPACING_SMALL, 0, 0, 0);
    QPushButton* toggle = new QPushButton("Controls"_L1, panel);
    toggle->setCheckable(true);
    toggle->setFocusPolicy(Qt::NoFocus);
    QLabel* reference = new QLabel(panel);
    reference->setWordWrap(true);
    reference->hide();
    layout->addWidget(toggle, 0, Qt::AlignLeft);
    layout->addWidget(reference);
    QAction* action = inoutNotice.addWidget(panel);
    action->setVisible(false);
    QObject::connect(toggle, &QPushButton::toggled, reference, [toggle, reference](bool isOpen) {
        toggle->setText(isOpen == true ? "Hide controls"_L1 : "Controls"_L1);
        reference->setVisible(isOpen);
    });
    QObject::connect(&inoutNotice,
                     &PlayProgressNotice::StageShown,
                     panel,
                     [action, toggle, reference](PlayProgressStage stage, bool isInViewport) {
                         const bool isStarting =
                             stage != PlayProgressStage::Hidden && stage != PlayProgressStage::Controllable;
                         if (isStarting == false)
                         {
                             toggle->setChecked(false);
                         }
                         reference->setText(DescribePlayControls(isInViewport));
                         // Toolbar actions relayout on a later event. Retire the button at handoff itself.
                         toggle->setVisible(isStarting);
                         action->setVisible(isStarting);
                     });
    return {toggle, reference};
}

#if defined(LUDUS_FIRST_PERSON_PLAYER) && defined(LUDUS_EDITOR_EXECUTABLE)
constexpr int WAIT_MILLISECONDS = 120'000;
constexpr QLatin1StringView WORLD = "first-play.world.json"_L1;
constexpr QLatin1StringView ENTRANCE = "entrance"_L1;
constexpr QLatin1StringView DOORWAY = "doorway"_L1;
constexpr foundation::math::Vector3d MOVED_EYE_WORLD{2, 1.6, 1};

QByteArray ReadBytes(const QString& path)
{
    QFile file(path);
    REQUIRE(file.open(QIODevice::ReadOnly) == true);
    return file.readAll();
}

void WriteBytes(const QString& path, const QByteArray& bytes)
{
    QFile file(path);
    REQUIRE(file.open(QIODevice::WriteOnly) == true);
    REQUIRE(file.write(bytes) == bytes.size());
}

// Only the preparation process waits. The adapter still owns cancellation, the snapshot and the real player.
QString WriteLauncher(const QTemporaryDir& tools, const QString& name, const QByteArray& before, QString executable)
{
    const QString path = tools.filePath(name);
    executable.replace(u'\'', "'\\''"_L1);
    WriteBytes(path,
               "#!/bin/sh\nset -eu\nroot=$(dirname \"$0\")\n" + before + "\nexec '" + executable.toUtf8() +
                   "' \"$@\"\n");
    REQUIRE(QFile::setPermissions(path, QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner) ==
            true);
    return path;
}

ToolingPaths PrepareTools(const QTemporaryDir& tools)
{
    ToolingPaths tooling;
    tooling.PythonPath = QStringLiteral(LUDUS_TEST_PYTHON);
    tooling.AdapterPath = QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT "/scripts/python/editor_tool.py");
    tooling.ToolingRoot = QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT);
    tooling.EditorExecutablePath = WriteLauncher(tools,
                                                 "prepare"_L1,
                                                 R"sh(
touch "$root/preparing"
if [ -f "$root/slow" ]; then sleep 8; fi
if [ -f "$root/fail" ]; then echo 'Fixture preparation failed. Remove the fail marker and retry.' >&2; exit 1; fi
)sh",
                                                 QStringLiteral(LUDUS_EDITOR_EXECUTABLE));
    tooling.BuiltInPlayerPath = WriteLauncher(tools,
                                              "player"_L1,
                                              R"sh(printf '%s' "$2" > "$root/started")sh",
                                              QStringLiteral(LUDUS_FIRST_PERSON_PLAYER));
    return tooling;
}

void ChooseStart(QAction& inoutSettings, const QString& spawn)
{
    bool hasChosen = false;
    QTimer timer;
    timer.setSingleShot(true);
    QObject::connect(&timer, &QTimer::timeout, [&]() {
        QDialog* dialogOrNull = qobject_cast<QDialog*>(QApplication::activeModalWidget());
        if (dialogOrNull == nullptr)
        {
            return;
        }
        QComboBox* choicesOrNull = dialogOrNull->findChild<QComboBox*>("playSetupSpawn"_L1);
        QPushButton* saveOrNull = dialogOrNull->findChild<QPushButton*>("playSetupAccept"_L1);
        if (choicesOrNull != nullptr && saveOrNull != nullptr)
        {
            choicesOrNull->setCurrentIndex(choicesOrNull->findData(spawn));
            saveOrNull->click();
            hasChosen = dialogOrNull->result() == QDialog::Accepted;
        }
        if (hasChosen == false)
        {
            dialogOrNull->reject();
        }
    });
    timer.start(0);
    inoutSettings.trigger();
    REQUIRE(hasChosen == true);
}

void SaveAndPlay(QAction& inoutPlay)
{
    bool hasSaved = false;
    QTimer timer;
    timer.setSingleShot(true);
    QObject::connect(&timer, &QTimer::timeout, [&]() {
        QMessageBox* boxOrNull = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
        if (boxOrNull != nullptr)
        {
            for (QAbstractButton* button : boxOrNull->buttons())
            {
                if (button->text() == "Save and Play"_L1)
                {
                    hasSaved = true;
                    button->click();
                    return;
                }
            }
            boxOrNull->reject();
        }
    });
    timer.start(0);
    inoutPlay.trigger();
    REQUIRE(hasSaved == true);
}

// A press reaches gameplay only if the red gate grows in the viewport. The first-person player looks down -Z.
int CountGatePixels(PreviewViewport& inoutViewport, const QString& path)
{
    if (QFileInfo::exists(path) == true)
    {
        REQUIRE(QFile::remove(path) == true);
    }
    QString error;
    // Showing play frames means the viewport reads the player's frames; it can still be drawing the first one.
    const bool hasStarted =
        QTest::qWaitFor([&] { return inoutViewport.SaveScreenshot(path, error); }, WAIT_MILLISECONDS);
    INFO(error.toStdString());
    REQUIRE(hasStarted == true);
    REQUIRE(QTest::qWaitFor([&] { return inoutViewport.IsTakingScreenshot() == false; }, WAIT_MILLISECONDS) == true);
    const QImage image(path);
    REQUIRE(image.isNull() == false);
    int count = 0;
    for (int y = 0; y < image.height(); ++y)
    {
        for (int x = 0; x < image.width(); ++x)
        {
            const QColor pixel = image.pixelColor(x, y);
            if (pixel.red() > 2 * pixel.green() && pixel.red() > 2 * pixel.blue())
            {
                ++count;
            }
        }
    }
    return count;
}

void CheckFirstMovement(WorldWorkspace& inoutWorld, const QTemporaryDir& tools)
{
    PreviewViewport* viewportOrNull = nullptr;
    for (PreviewViewport* candidate : inoutWorld.window()->findChildren<PreviewViewport*>())
    {
        if (&candidate->GetFrameSource() == inoutWorld.GetPlaySourceOrNull())
        {
            viewportOrNull = candidate;
            break;
        }
    }
    REQUIRE(viewportOrNull != nullptr);
    const int before = CountGatePixels(*viewportOrNull, tools.filePath("before.png"_L1));
    REQUIRE(before > 0);
    QFocusEvent focus(QEvent::FocusIn, Qt::MouseFocusReason);
    QApplication::sendEvent(viewportOrNull, &focus);
    constexpr foundation::uint32 COCOA_W = 0x0D;
    QKeyEvent press(QEvent::KeyPress, Qt::Key_W, Qt::NoModifier, 0, COCOA_W, 0);
    QKeyEvent release(QEvent::KeyRelease, Qt::Key_W, Qt::NoModifier, 0, COCOA_W, 0);
    QApplication::sendEvent(viewportOrNull, &press);
    constexpr int WALK_MILLISECONDS = 400;
    QTest::qWait(WALK_MILLISECONDS);
    QApplication::sendEvent(viewportOrNull, &release);
    const int after = CountGatePixels(*viewportOrNull, tools.filePath("after.png"_L1));
    WARN("Gate pixels before and after the first W press: " << before << " -> " << after);
    CHECK(after > before);
}
#endif
} // namespace

TEST_CASE("Optional first-Play controls leave Cancel and notes available and close on handoff",
          "[editor][play][first-play-study]")
{
    QWidget host;
    QVBoxLayout layout(&host);
    PlayProgressNotice notice(&host);
    layout.addWidget(&notice);
    const ControlsTrial trial = AddControlsTrial(notice);
    QPushButton* stopOrNull = notice.findChild<QPushButton*>("playProgressStop"_L1);
    REQUIRE(stopOrNull != nullptr);
    QSignalSpy stops(&notice, &PlayProgressNotice::StopRequested);
    host.resize(800, 160);
    host.show();
    for (bool isInViewport : {true, false})
    {
        notice.ShowStage(PlayProgressStage::PreparingWorld, "first-play"_L1, "Entrance"_L1, isInViewport);
        notice.SetNote({});
        REQUIRE(QTest::qWaitFor([&] { return trial.Toggle->isVisible(); }) == true);
        CHECK(trial.Toggle->isChecked() == false);
        CHECK(trial.Toggle->focusPolicy() == Qt::NoFocus);
        QTest::mouseClick(trial.Toggle, Qt::LeftButton);
        REQUIRE(trial.Reference->isVisible() == true);
        CHECK(trial.Reference->text().contains("WASD"_L1) == true);
        CHECK(trial.Reference->text().contains("Space"_L1) == true);
        CHECK(trial.Reference->text().contains("Enter"_L1) == (isInViewport == false));
        QApplication::processEvents();
        const QString captures = qEnvironmentVariable("LUDUS_EDITOR_LAYOUT_CAPTURE");
        if (captures.isEmpty() == false && isInViewport == true)
        {
            REQUIRE(notice.grab().save(captures + "-first-play-controls.png"_L1) == true);
        }
        notice.SetNote("Engine Raster leaves a component out."_L1);
        QApplication::processEvents();
        CHECK(notice.GetNote() == "Engine Raster leaves a component out."_L1);
        CHECK(stopOrNull->text() == "Cancel"_L1);
        CHECK(host.childAt(stopOrNull->mapTo(&host, stopOrNull->rect().center())) == stopOrNull);
        QTest::mouseClick(stopOrNull, Qt::LeftButton);
        REQUIRE(stops.size() == 1);
        stops.clear();
        notice.ShowStage(PlayProgressStage::Hidden, {}, {}, isInViewport);
        CHECK(trial.Toggle->isChecked() == false);
        notice.ShowStage(PlayProgressStage::PreparingWorld, "first-play"_L1, "Entrance"_L1, isInViewport);
        REQUIRE(QTest::qWaitFor([&] { return trial.Toggle->isVisible(); }) == true);
        QTest::mouseClick(trial.Toggle, Qt::LeftButton);
        notice.ShowStage(PlayProgressStage::WaitingForFirstFrame, "first-play"_L1, {}, isInViewport);
        CHECK(QTest::qWaitFor([&] { return trial.Reference->isVisible(); }) == true);
        notice.ShowStage(PlayProgressStage::Controllable, "first-play"_L1, {}, isInViewport);
        CHECK(trial.Toggle->isVisible() == false);
        CHECK(trial.Reference->isVisible() == false);
        CHECK(stopOrNull->text() == "Stop"_L1);
        notice.ShowStage(PlayProgressStage::Hidden, {}, {}, isInViewport);
    }
}

#if defined(LUDUS_FIRST_PERSON_PLAYER) && defined(LUDUS_EDITOR_EXECUTABLE)
namespace
{
struct StartingView
{
    QByteArray SavedWorld;
    QString Pose;
};

void RejectDoorway(QAction& inoutPlay, bool shouldExplore)
{
    QString cue;
    QTimer watcher;
    QObject::connect(&watcher, &QTimer::timeout, [&]() {
        QMessageBox* boxOrNull = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
        if (boxOrNull == nullptr)
        {
            return;
        }
        watcher.stop();
        cue = boxOrNull->text() + u' ' + boxOrNull->informativeText();
        CHECK(boxOrNull->objectName() == "playSpawnRepair"_L1);
        CHECK(boxOrNull->defaultButton() == boxOrNull->button(QMessageBox::Cancel));
        if (shouldExplore == true)
        {
            QPushButton* showOrNull = boxOrNull->findChild<QPushButton*>("playSpawnShow"_L1);
            if (showOrNull != nullptr)
            {
                showOrNull->click();
                return;
            }
        }
        boxOrNull->reject();
    });
    constexpr int POLL_MILLISECONDS = 10;
    watcher.start(POLL_MILLISECONDS);
    inoutPlay.trigger();
    REQUIRE(QTest::qWaitFor([&] { return cue.isEmpty() == false; }, WAIT_MILLISECONDS) == true);
    WARN("Blocked launch: " << cue.toStdString());
    CHECK(cue.contains("Doorway"_L1) == true);
    CHECK(cue.contains("overlaps"_L1) == true);
}

void RunFacilitatedSession(MainWindow& inoutWindow,
                           PlayProgressNotice& inoutNotice,
                           const QTemporaryDir& tools,
                           const QString& variant)
{
    REQUIRE((variant == "baseline"_L1 || variant == "controls"_L1 || variant == "warm"_L1 || variant == "failure"_L1 ||
             variant == "recovery"_L1));
    QElapsedTimer elapsed;
    elapsed.start();
    QObject session;
    const auto report = [&](const QString& event) { WARN(elapsed.elapsed() << " ms " << event.toStdString()); };
    if (variant == "controls"_L1 || variant == "warm"_L1 || variant == "failure"_L1)
    {
        const ControlsTrial trial = AddControlsTrial(inoutNotice);
        QObject::connect(trial.Toggle, &QPushButton::clicked, &session, [&](bool isOpen) {
            report(isOpen == true ? "Opened Controls"_L1 : "Closed Controls"_L1);
        });
    }
    if (variant != "warm"_L1 && variant != "recovery"_L1)
    {
        WriteBytes(tools.filePath("slow"_L1), {});
    }
    if (variant == "failure"_L1)
    {
        WriteBytes(tools.filePath("fail"_L1), {});
    }
    QLabel* textOrNull = inoutNotice.findChild<QLabel*>("playProgressText"_L1);
    REQUIRE(textOrNull != nullptr);
    QObject::connect(&inoutNotice, &PlayProgressNotice::StageShown, &session, [&](PlayProgressStage stage, bool) {
        report(stage == PlayProgressStage::Hidden ? "Notice dismissed"_L1 : textOrNull->text());
    });
    report("Ready for the author. Close the editor to end this session."_L1);
    constexpr int SESSION_MILLISECONDS = 30 * 60 * 1000;
    REQUIRE(QTest::qWaitFor([&] { return inoutWindow.isVisible() == false; }, SESSION_MILLISECONDS) == true);
}

// Each run starts in a fresh project. Settings are committed before taking the rejected-launch baseline:
// accepting Set Up & Play itself intentionally writes ludus.start.json.
StartingView RunFirstPlay(bool shouldInterrupt, const QString& variant = {})
{
    QTemporaryDir project;
    QTemporaryDir tools;
    REQUIRE(project.isValid() == true);
    REQUIRE(tools.isValid() == true);
    const QDir root(QFileInfo(project.path()).canonicalFilePath());
    const QString descriptor = root.filePath("ludus.project.json"_L1);
    const QString worldPath = root.filePath(WORLD);
    const QString startPath = root.filePath(QString::fromLatin1(PLAY_START_FILE_NAME));
    WriteBytes(descriptor, R"({"version":1,"name":"demo","provider":"cmake","source_dir":".",
        "preset":"linux-clang-development","target":"app","run":{"cwd":".","args":[]}})");
    REQUIRE(QFile::copy(QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT "/tests/fixtures/first_play/first-play.world.json"),
                        worldPath) == true);
    const QByteArray projectBytes = ReadBytes(descriptor);
    const QByteArray original = ReadBytes(worldPath);
    const ToolingPaths tooling = PrepareTools(tools);
    EditorController controller(tooling, nullptr, tools.filePath("recent.json"_L1));
    MainWindow window(&controller, nullptr, tools.filePath("workspace.json"_L1));
    window.show();
    REQUIRE(QTest::qWaitForWindowExposed(&window) == true);
    controller.OpenProject(descriptor);
    QAction* playOrNull = window.findChild<QAction*>("play.start"_L1);
    QAction* settingsOrNull = window.findChild<QAction*>("play.settings"_L1);
    QAction* selectedOrNull = window.findChild<QAction*>("play.selectedSpawn"_L1);
    WorldWorkspace* worldOrNull = window.findChild<WorldWorkspace*>();
    PlayProgressNotice* noticeOrNull = window.findChild<PlayProgressNotice*>();
    REQUIRE(playOrNull != nullptr);
    REQUIRE(settingsOrNull != nullptr);
    REQUIRE(selectedOrNull != nullptr);
    REQUIRE(worldOrNull != nullptr);
    REQUIRE(noticeOrNull != nullptr);
    QPushButton* stopOrNull = noticeOrNull->findChild<QPushButton*>("playProgressStop"_L1);
    REQUIRE(stopOrNull != nullptr);
    const auto isIdle = [&] {
        return controller.State().OperationPhase == Phase::Idle && playOrNull->isEnabled() == true &&
               controller.State().Result.Kind != Outcome::None;
    };
    REQUIRE(QTest::qWaitFor(isIdle, WAIT_MILLISECONDS) == true);
    const PlayMode previousMode = worldOrNull->GetPlayMode();
    const QScopeGuard restore([&] { worldOrNull->SetPlayMode(previousMode); });
    worldOrNull->SetPlayMode(PlayMode::InViewport);
    REQUIRE(window.GetDocumentWell().OpenDocument(worldOrNull) == true);
    REQUIRE(worldOrNull->Open(worldPath) == true);
    const auto isReady = [&] {
        RenderScene scene;
        foundation::math::Vector3d eyeWorld;
        return isIdle() == true && worldOrNull->IsPlayViewportReady() == true &&
               worldOrNull->GetPlaySpawnCheck(DOORWAY, scene, eyeWorld) == true;
    };
    REQUIRE(QTest::qWaitFor(isReady, WAIT_MILLISECONDS) == true);
    if (variant.isEmpty() == false)
    {
        if (variant != "recovery"_L1)
        {
            ChooseStart(*settingsOrNull, ENTRANCE);
        }
        RunFacilitatedSession(window, *noticeOrNull, tools, variant);
        return {};
    }

    const QString started = tools.filePath("started"_L1);
    const QString preparing = tools.filePath("preparing"_L1);
    const QString slow = tools.filePath("slow"_L1);
    ChooseStart(*settingsOrNull, DOORWAY);
    const QByteArray blockedStart = ReadBytes(startPath);
    REQUIRE(worldOrNull->SelectEntity("gate"_L1) == true);
    RejectDoorway(*playOrNull, shouldInterrupt);
    CHECK(ReadBytes(descriptor) == projectBytes);
    CHECK(ReadBytes(startPath) == blockedStart);
    CHECK(ReadBytes(worldPath) == original);
    CHECK(worldOrNull->Dirty() == false);
    CHECK(QFileInfo::exists(preparing) == false);
    CHECK(QFileInfo::exists(started) == false);
    if (shouldInterrupt == true)
    {
        CHECK(worldOrNull->GetSelectedEntity() == DOORWAY);
        REQUIRE(worldOrNull->SelectEntity(ENTRANCE) == true);
    }
    else
    {
        ChooseStart(*settingsOrNull, ENTRANCE);
    }
    const auto checkRestored = [&](const gameplay::camera::CameraPose& pose, const QString& selection) {
        REQUIRE(QTest::qWaitFor(isReady, WAIT_MILLISECONDS) == true);
        CHECK(worldOrNull->IsPlayingInViewport() == false);
        CHECK(worldOrNull->GetRenderPreview().GetVisibleCameraSample().Pose == pose);
        CHECK(worldOrNull->GetSelectedEntity() == selection);
        CHECK(noticeOrNull->isHidden() == true);
        CHECK(ReadBytes(descriptor) == projectBytes);
    };
    const auto awaitPose = [&]() {
        const QRegularExpression pose("Starting pose at entrance eye (\\S+) (\\S+) (\\S+) yaw (\\S+) pitch (\\S+)"_L1);
        const bool isReadyToMove = QTest::qWaitFor(
            [&] {
                return noticeOrNull->GetStage() == PlayProgressStage::Controllable &&
                       worldOrNull->IsShowingPlayFrames() == true && controller.Log().Text().contains(pose);
            },
            WAIT_MILLISECONDS);
        INFO(controller.State().Result.Message.toStdString());
        INFO(controller.Log().Text().toStdString());
        REQUIRE(isReadyToMove == true);
        REQUIRE(ReadBytes(started) == "entrance");
        const QRegularExpressionMatch match = pose.match(controller.Log().Text());
        WARN(match.captured().toStdString());
        return match.captured();
    };
    const auto editorPose = [&] { return worldOrNull->GetRenderPreview().GetVisibleCameraSample().Pose; };
    const gameplay::camera::CameraPose beforeRecovery = editorPose();
    const QString selection = worldOrNull->GetSelectedEntity();
    controller.ClearOutput();
    (shouldInterrupt == true ? selectedOrNull : playOrNull)->trigger();
    const QString recovered = awaitPose();
    stopOrNull->click();
    checkRestored(beforeRecovery, selection);
    CHECK(ReadBytes(worldPath) == original);
    PlayStartSettings saved;
    QString error;
    REQUIRE(ReadPlayStartSettings(root.path(), saved, error) == PlayStartReadStatus::Ok);
    CHECK(saved.World == WORLD);
    CHECK(saved.Spawn == (shouldInterrupt == true ? DOORWAY : ENTRANCE));
    if (shouldInterrupt == true)
    {
        CHECK(ReadBytes(startPath) == blockedStart);
        ChooseStart(*settingsOrNull, ENTRANCE);
    }
    const QByteArray validStart = ReadBytes(startPath);
    REQUIRE(QFile::remove(started) == true);
    REQUIRE(QFile::remove(preparing) == true);
    REQUIRE(worldOrNull->MovePlayerSpawn(ENTRANCE, MOVED_EYE_WORLD) == true);
    REQUIRE(worldOrNull->SelectEntity("gate"_L1) == true);
    const gameplay::camera::CameraPose beforeEditPlay = editorPose();
    if (shouldInterrupt == true)
    {
        WriteBytes(slow, {});
    }
    controller.ClearOutput();
    SaveAndPlay(*playOrNull);
    REQUIRE(QTest::qWaitFor([&] { return QFileInfo::exists(preparing); }, WAIT_MILLISECONDS) == true);
    REQUIRE(worldOrNull->Dirty() == false);
    const QByteArray edited = ReadBytes(worldPath);
    REQUIRE(edited != original);
    WorldDocument disk;
    REQUIRE(LoadSavedProjectWorld(root.path(), WORLD, disk, error) == true);
    const QJsonObject transform =
        disk.Entity(ENTRANCE).value("components"_L1).toObject().value("transform"_L1).toObject();
    CHECK(transform.value("x"_L1).toDouble() == MOVED_EYE_WORLD.X);
    CHECK(transform.value("y"_L1).toDouble() == MOVED_EYE_WORLD.Y);
    CHECK(transform.value("z"_L1).toDouble() == MOVED_EYE_WORLD.Z);
    if (shouldInterrupt == true)
    {
        REQUIRE(noticeOrNull->GetStage() == PlayProgressStage::PreparingWorld);
        stopOrNull->click();
        checkRestored(beforeEditPlay, "gate"_L1);
        CHECK(controller.State().Result.Kind == Outcome::Cancelled);
        CHECK(QFileInfo::exists(started) == false);
        CHECK(ReadBytes(worldPath) == edited);
        CHECK(ReadBytes(startPath) == validStart);
        CHECK(worldOrNull->Dirty() == false);
        REQUIRE(QFile::remove(slow) == true);
        playOrNull->trigger();
    }
    const QString pose = awaitPose();
    CHECK(pose != recovered);
    stopOrNull->click();
    checkRestored(beforeEditPlay, "gate"_L1);
    CHECK(ReadBytes(worldPath) == edited);
    CHECK(ReadBytes(startPath) == validStart);
    // Repeat the same slow preparation in each project with the only difference being the reference.
    const auto startSlow = [&] {
        REQUIRE(QFile::remove(started) == true);
        REQUIRE(QFile::remove(preparing) == true);
        WriteBytes(slow, {});
        controller.ClearOutput();
        playOrNull->trigger();
        REQUIRE(QTest::qWaitFor([&] { return QFileInfo::exists(preparing); }, WAIT_MILLISECONDS) == true);
        REQUIRE(noticeOrNull->GetStage() == PlayProgressStage::PreparingWorld);
        REQUIRE(stopOrNull->isVisible() == true);
    };
    const auto finishWalk = [&] {
        REQUIRE(awaitPose() == pose);
        CheckFirstMovement(*worldOrNull, tools);
        stopOrNull->click();
        checkRestored(beforeEditPlay, "gate"_L1);
        CHECK(ReadBytes(worldPath) == edited);
        CHECK(ReadBytes(startPath) == validStart);
    };
    if (shouldInterrupt == false)
    {
        startSlow();
        finishWalk();
    }
    else
    {
        const ControlsTrial trial = AddControlsTrial(*noticeOrNull);
        startSlow();
        QTest::mouseClick(trial.Toggle, Qt::LeftButton);
        REQUIRE(trial.Reference->isVisible() == true);
        finishWalk();
        CHECK(trial.Toggle->isChecked() == false);
        REQUIRE(QFile::remove(slow) == true);
        controller.ClearOutput();
        playOrNull->trigger();
        finishWalk(); // Warm Play needs no action on Controls.

        startSlow();
        REQUIRE(QTest::qWaitFor([&] { return trial.Toggle->isVisible(); }) == true);
        QTest::mouseClick(trial.Toggle, Qt::LeftButton);
        REQUIRE(trial.Reference->isVisible() == true);
        QTest::mouseClick(stopOrNull, Qt::LeftButton);
        checkRestored(beforeEditPlay, "gate"_L1);
        CHECK(controller.State().Result.Kind == Outcome::Cancelled);
        CHECK(QFileInfo::exists(started) == false);
        CHECK(trial.Toggle->isChecked() == false);

        REQUIRE(QFile::remove(preparing) == true);
        WriteBytes(tools.filePath("fail"_L1), {});
        playOrNull->trigger();
        REQUIRE(QTest::qWaitFor([&] { return QFileInfo::exists(preparing); }, WAIT_MILLISECONDS) == true);
        REQUIRE(QTest::qWaitFor([&] { return trial.Toggle->isVisible(); }) == true);
        QTest::mouseClick(trial.Toggle, Qt::LeftButton);
        REQUIRE(trial.Reference->isVisible() == true);
        checkRestored(beforeEditPlay, "gate"_L1);
        CHECK(controller.State().Result.Kind == Outcome::Failed);
        CHECK(controller.State().Result.Message.contains("Output"_L1) == true);
        CHECK(controller.Log().Text().contains("Remove the fail marker"_L1) == true);
        CHECK(trial.Reference->isVisible() == false);
        CHECK(QFileInfo::exists(started) == false);
        CHECK(ReadBytes(worldPath) == edited);
        CHECK(ReadBytes(startPath) == validStart);
    }
    worldOrNull->StopPreview();
    return {edited, pose};
}
} // namespace
#endif

TEST_CASE("First Play recovers without geometry edits and retries the saved pose after Cancel",
          "[editor][play][.play-native][first-play-retry]")
{
#if defined(LUDUS_FIRST_PERSON_PLAYER) && defined(LUDUS_EDITOR_EXECUTABLE)
    // The Editor's message boxes are native alerts on macOS, which activeModalWidget() cannot find and the test cannot
    // press, so the run would wait forever. Only the facilitated session below shows an author the native ones.
    const bool hasNonNativeDialogs = QApplication::testAttribute(Qt::AA_DontUseNativeDialogs);
    QApplication::setAttribute(Qt::AA_DontUseNativeDialogs, true);
    const QScopeGuard restoreDialogs(
        [hasNonNativeDialogs]() { QApplication::setAttribute(Qt::AA_DontUseNativeDialogs, hasNonNativeDialogs); });
    const StartingView normal = RunFirstPlay(false);
    const StartingView retry = RunFirstPlay(true);
    CHECK(normal.SavedWorld == retry.SavedWorld);
    CHECK(normal.Pose == retry.Pose);
#else
    SKIP("Requires the macOS Editor and Metal player.");
#endif
}

TEST_CASE("Facilitated first-Play session", "[editor][.first-play-author]")
{
#if defined(LUDUS_FIRST_PERSON_PLAYER) && defined(LUDUS_EDITOR_EXECUTABLE)
    const QString variant = qEnvironmentVariable("LUDUS_FIRST_PLAY_STUDY");
    if (variant.isEmpty() == true)
    {
        SKIP("Choose a LUDUS_FIRST_PLAY_STUDY variant in the Playable World guide.");
    }
    static_cast<void>(RunFirstPlay(false, variant));
#else
    SKIP("Requires the macOS Editor and Metal player.");
#endif
}
} // namespace ludus::editor::tests
