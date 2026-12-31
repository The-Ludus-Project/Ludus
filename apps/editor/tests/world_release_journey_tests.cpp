// Native acceptance of the saved-World boundary between unsaved edits, Play and macOS World Release.
//
// Bjarnason and Borg, "Aligning Requirements and Testing" (harvest the trace links), and Pangas et al.'s
// Firefox test-planning study (pp. 41–47) motivate checking the authored binding against each package with
// explicit preconditions and expected outcomes. See docs/architecture/playable-world-workflow.md.
#include "internal/controller.h"
#include "internal/main_window.h"
#include "internal/play_progress.h"
#include "internal/world_workspace.h"

#include <ludus/foundation/base/types.h>

#include <catch2/catch_test_macros.hpp>

#include <QAbstractButton>
#include <QAction>
#include <QApplication>
#include <QComboBox>
#include <QCryptographicHash>
#include <QDebug>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPixmap>
#include <QPlainTextEdit>
#include <QProcess>
#include <QPushButton>
#include <QScopeGuard>
#include <QTemporaryDir>
#include <QTest>
#include <QTextCursor>
#include <QTimer>
#include <QWidget>

#include <string>

#if defined(Q_OS_MACOS) && defined(LUDUS_EDITOR_EXECUTABLE) && defined(LUDUS_FIRST_PERSON_PLAYER)
namespace
{
using namespace ludus::editor;
using namespace ludus::foundation;
using namespace Qt::StringLiterals;
constexpr int32 WORKSPACE_TIMEOUT = 30'000;
// A first package builds the entire Release engine before it can cook the World.
constexpr int32 ENGINE_BUILD_TIMEOUT = 90 * 60 * 1000;
constexpr int32 PACKAGE_TIMEOUT = 300'000;
constexpr int32 PROMPT_POLL_MILLISECONDS = 25;
constexpr int32 PLAY_TIMEOUT = 180'000;
constexpr int32 FILE_WATCH_SETTLE_MILLISECONDS = 1500;
constexpr QLatin1StringView PROFILE{"macos-world-release"};
constexpr QLatin1StringView SWITCH{"wall.switch"};

enum class SavePromptAnswer : uint8
{
    Cancel,
    SaveAndContinue,
};

QString GetSha256(const QString& path)
{
    QFile file(path);
    REQUIRE(file.open(QIODevice::ReadOnly) == true);
    return QString::fromLatin1(QCryptographicHash::hash(file.readAll(), QCryptographicHash::Sha256).toHex());
}

QString GetFixturePath()
{
    return QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT "/apps/first_person_player/tests/release_fixture.py");
}

void RunFixture(const QStringList& arguments)
{
    QProcess process;
    process.setProcessChannelMode(QProcess::MergedChannels);
    process.start(QStringLiteral(LUDUS_TEST_PYTHON), QStringList{GetFixturePath()} + arguments);
    REQUIRE(process.waitForFinished(PACKAGE_TIMEOUT) == true);
    const QByteArray output = process.readAll();
    INFO(output.toStdString());
    REQUIRE(process.exitStatus() == QProcess::NormalExit);
    REQUIRE(process.exitCode() == 0);
    qInfo().noquote() << output.trimmed();
}

QStringList ListPackages(const QString& project)
{
    return QDir(QDir(project).filePath("out/packages/"_L1 + PROFILE)).entryList(QDir::Dirs | QDir::NoDotAndDotDot);
}

QString GetSwitchTarget(const QString& worldPath)
{
    QFile file(worldPath);
    REQUIRE(file.open(QIODevice::ReadOnly) == true);
    for (const QJsonValue& entity : QJsonDocument::fromJson(file.readAll()).object().value("entities"_L1).toArray())
    {
        if (entity.toObject().value("id"_L1).toString() == SWITCH)
        {
            return entity.toObject()
                .value("components"_L1)
                .toObject()
                .value("onInteract"_L1)
                .toObject()
                .value("light"_L1)
                .toString();
        }
    }
    return {};
}

/// Answer the modal box named `name` with the button whose text is `button`, if it opens while `action` runs.
/// @return Whether the box opened.
template <typename Action>
bool AnswerModal(QLatin1StringView name, QLatin1StringView button, Action&& action)
{
    bool isShown = false;
    QTimer answer;
    answer.setInterval(PROMPT_POLL_MILLISECONDS);
    QObject::connect(&answer, &QTimer::timeout, [&isShown, name, button]() {
        QMessageBox* boxOrNull = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
        if (boxOrNull == nullptr || boxOrNull->objectName() != name)
        {
            return;
        }
        isShown = true;
        for (QAbstractButton* candidate : boxOrNull->buttons())
        {
            if (candidate->text() == button)
            {
                candidate->click();
                return;
            }
        }
        boxOrNull->reject();
    });
    answer.start();
    action();
    answer.stop();
    return isShown;
}

QAction& GetPackageAction(MainWindow& inoutWindow)
{
    QAction* packageOrNull = nullptr;
    for (QAction* action : inoutWindow.findChildren<QAction*>())
    {
        if (action->text() == "&Package Release..."_L1)
        {
            packageOrNull = action;
        }
    }
    REQUIRE(packageOrNull != nullptr);
    return *packageOrNull;
}

QJsonArray ReadEngineSelections(const QString& project)
{
    QFile settings(QDir(project).filePath(".ludus/local.json"_L1));
    REQUIRE(settings.open(QIODevice::ReadOnly) == true);
    return QJsonDocument::fromJson(settings.readAll()).object().value("sdk_overrides"_L1).toArray();
}

void CaptureStep(QWidget& inoutWidget, QLatin1StringView name)
{
    const QString folder = qEnvironmentVariable("LUDUS_FIRST_PACKAGE_CAPTURE");
    if (folder.isEmpty() == false)
    {
        REQUIRE(QDir().mkpath(folder) == true);
        REQUIRE(inoutWidget.grab().save(QDir(folder).filePath(name)) == true);
    }
}

void CreateFirstPersonProject(MainWindow& inoutWindow, const QString& parent)
{
    QPushButton* welcomeOrNull = inoutWindow.findChild<QPushButton*>("welcomeNewProject"_L1);
    REQUIRE(welcomeOrNull != nullptr);
    REQUIRE(welcomeOrNull->isVisible() == true);
    welcomeOrNull->click();
    QDialog* dialogOrNull = inoutWindow.findChild<QDialog*>("newProjectDialog"_L1);
    REQUIRE(dialogOrNull != nullptr);
    REQUIRE(QTest::qWaitForWindowExposed(dialogOrNull) == true);
    QLineEdit* locationOrNull = dialogOrNull->findChild<QLineEdit*>("newProjectLocation"_L1);
    QComboBox* templateOrNull = dialogOrNull->findChild<QComboBox*>("newProjectTemplate"_L1);
    QDialogButtonBox* buttonsOrNull = dialogOrNull->findChild<QDialogButtonBox*>();
    REQUIRE(locationOrNull != nullptr);
    REQUIRE(templateOrNull != nullptr);
    REQUIRE(buttonsOrNull != nullptr);
    locationOrNull->setText(parent);
    templateOrNull->setCurrentText(QStringLiteral("First Person"));
    REQUIRE(templateOrNull->currentData().toString() == "first-person"_L1);
    REQUIRE(buttonsOrNull->button(QDialogButtonBox::Ok)->isEnabled() == true);
    CaptureStep(*dialogOrNull, "new-project.png"_L1);
    buttonsOrNull->button(QDialogButtonBox::Ok)->click();
}

/// Choose Release → Package Release, select the World profile and answer its save prompt if it opens.
/// @return Whether the Save Before Packaging prompt opened.
bool PackageFromDialog(MainWindow& inoutWindow,
                       QAction& inoutPackage,
                       const QString& version,
                       const QString& sdk,
                       SavePromptAnswer answer)
{
    inoutPackage.trigger();
    QDialog* dialogOrNull = nullptr;
    REQUIRE(QTest::qWaitFor(
                [&inoutWindow, &dialogOrNull] {
                    for (QDialog* candidate : inoutWindow.findChildren<QDialog*>())
                    {
                        if (candidate->windowTitle() == "Package Release"_L1 && candidate->isVisible() == true)
                        {
                            dialogOrNull = candidate;
                            return true;
                        }
                    }
                    return false;
                },
                WORKSPACE_TIMEOUT) == true);
    QComboBox* profileOrNull = dialogOrNull->findChild<QComboBox*>();
    REQUIRE(profileOrNull != nullptr);
    QLineEdit* versionOrNull = nullptr;
    QLineEdit* sdkOrNull = nullptr;
    for (QLineEdit* field : dialogOrNull->findChildren<QLineEdit*>(Qt::FindDirectChildrenOnly))
    {
        if (field->placeholderText().isEmpty() == true)
        {
            versionOrNull = field;
        }
        else
        {
            sdkOrNull = field;
        }
    }
    REQUIRE(versionOrNull != nullptr);
    REQUIRE(sdkOrNull != nullptr);
    if (sdk.isEmpty() == true)
    {
        // A new First Person project must package with the defaults the author sees.
        REQUIRE(QTest::qWaitForWindowExposed(dialogOrNull) == true);
        REQUIRE(profileOrNull->currentText() == PROFILE);
        REQUIRE(versionOrNull->text() == version);
        REQUIRE(sdkOrNull->text().isEmpty() == true);
        CaptureStep(*dialogOrNull, "package-release.png"_L1);
    }
    else
    {
        profileOrNull->setCurrentText(PROFILE);
        versionOrNull->setText(version);
        sdkOrNull->setText(sdk);
    }
    QDialogButtonBox* buttonsOrNull = dialogOrNull->findChild<QDialogButtonBox*>();
    REQUIRE(buttonsOrNull != nullptr);
    CHECK(buttonsOrNull->button(QDialogButtonBox::Ok)->text() == "Package"_L1);
    const QLatin1StringView button = answer == SavePromptAnswer::SaveAndContinue ? "Save and Continue"_L1 : "Cancel"_L1;
    return AnswerModal("worldReleaseSaveConfirm"_L1, button, [buttonsOrNull]() {
        buttonsOrNull->button(QDialogButtonBox::Ok)->click();
    });
}

void WaitForPackage(EditorController& inoutController, int32 timeout = PACKAGE_TIMEOUT)
{
    const bool hasFinished = QTest::qWaitFor(
        [&inoutController] {
            return inoutController.Caps().CanCloseImmediately && inoutController.State().Result.Kind != Outcome::None;
        },
        timeout);
    INFO(inoutController.JobDetails().toStdString());
    INFO(inoutController.Log().Text().toStdString());
    REQUIRE(hasFinished == true);
    REQUIRE(inoutController.State().Result.Kind == Outcome::Success);
}

QString GetCreatedPackage(const QString& project, const QStringList& before)
{
    QStringList created;
    for (const QString& folder : ListPackages(project))
    {
        if (before.contains(folder) == false)
        {
            created.append(folder);
        }
    }
    REQUIRE(created.size() == 1);
    return QDir(project).filePath("out/packages/"_L1 + PROFILE + '/'_L1 + created.first());
}

void VerifyPackage(const QString& package, const QString& worldSha256, QLatin1StringView target, const QString& work)
{
    RunFixture({QStringLiteral("verify-cycle-package"),
                QStringLiteral("--package"),
                package,
                QStringLiteral("--world-sha256"),
                worldSha256,
                QStringLiteral("--target"),
                QString(target),
                QStringLiteral("--work"),
                work});
}
} // namespace

// Run on a clean macOS Editor checkout with a Development SDK and no prepared Release SDK.
// QT_QPA_PLATFORM=cocoa LUDUS_SDK_STORE="$(mktemp -d)" out/build/macos-clang-development/apps/editor/ludus_editor_tests
// '[.macos-first-package]'
TEST_CASE("Cocoa New Project prepares a Release engine and packages the First Person World", "[.macos-first-package]")
{
    REQUIRE(QApplication::platformName() == QStringLiteral("cocoa"));
    const QString store = qEnvironmentVariable("LUDUS_SDK_STORE");
    REQUIRE(store.isEmpty() == false);
    REQUIRE(QDir::isAbsolutePath(store) == true);
    REQUIRE(QDir(store).exists() == true);
    REQUIRE(QDir(store).isEmpty() == true);
    QTemporaryDir temporary;
    REQUIRE(temporary.isValid() == true);
    ToolingPaths tooling;
    tooling.ToolingRoot = QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT);
    tooling.PythonPath = QDir(tooling.ToolingRoot).filePath("out/host-tools/venv/bin/python"_L1);
    tooling.AdapterPath = QDir(tooling.ToolingRoot).filePath("scripts/python/editor_tool.py"_L1);
    tooling.EditorExecutablePath = QStringLiteral(LUDUS_EDITOR_EXECUTABLE);
    tooling.BuiltInPlayerPath = QStringLiteral(LUDUS_FIRST_PERSON_PLAYER);
    EditorController controller(tooling, nullptr, temporary.filePath("recent.json"_L1));
    MainWindow window(&controller, nullptr, temporary.filePath("workspace.json"_L1));
    window.show();
    REQUIRE(QTest::qWaitForWindowExposed(&window) == true);
    CreateFirstPersonProject(window, QFileInfo(temporary.path()).canonicalFilePath());
    QAction& package = GetPackageAction(window);
    const bool isReady = QTest::qWaitFor(
        [&]() {
            return controller.Caps().CanPackage == true && package.isEnabled() == true &&
                   controller.State().Result.Kind == Outcome::Success;
        },
        PACKAGE_TIMEOUT);
    INFO(controller.JobDetails().toStdString());
    REQUIRE(isReady == true);
    const QString project = QFileInfo(controller.State().DescriptorPath).absolutePath();
    const QJsonArray before = ReadEngineSelections(project);
    REQUIRE(before.size() == 1);
    REQUIRE(before.first().toObject().value("flavor"_L1).toString() == "Development"_L1);
    REQUIRE(ListPackages(project).isEmpty() == true);

    // Cocoa presents QMessageBox as a native sheet without an exposed QWidget. Keep the Editor on screen
    // and use Qt's message box for this question so the test can capture and press the visible button.
    const bool hasNonNativeDialogs = QApplication::testAttribute(Qt::AA_DontUseNativeDialogs);
    QApplication::setAttribute(Qt::AA_DontUseNativeDialogs, true);
    const QScopeGuard restoreDialogs(
        [hasNonNativeDialogs]() { QApplication::setAttribute(Qt::AA_DontUseNativeDialogs, hasNonNativeDialogs); });
    REQUIRE(PackageFromDialog(window, package, "0.1.0"_L1, {}, SavePromptAnswer::Cancel) == false);
    QMessageBox* questionOrNull = nullptr;
    const bool hasOffer = QTest::qWaitFor(
        [&]() {
            questionOrNull = window.findChild<QMessageBox*>("releaseEngineDialog"_L1);
            return questionOrNull != nullptr && questionOrNull->isVisible() == true;
        },
        WORKSPACE_TIMEOUT);
    INFO(controller.JobDetails().toStdString());
    REQUIRE(hasOffer == true);
    REQUIRE(QTest::qWaitForWindowExposed(questionOrNull) == true);
    REQUIRE(ReadEngineSelections(project) == before);
    QPushButton* prepareOrNull = questionOrNull->findChild<QPushButton*>("releaseEnginePrepareButton"_L1);
    REQUIRE(prepareOrNull != nullptr);
    CaptureStep(*questionOrNull, "prepare-and-package.png"_L1);
    prepareOrNull->click();
    REQUIRE(controller.Caps().CanStop == true);
    QPlainTextEdit* outputOrNull = window.findChild<QPlainTextEdit*>("workspaceOutput"_L1);
    REQUIRE(outputOrNull != nullptr);
    const bool hasProgress = QTest::qWaitFor(
        [&]() {
            return outputOrNull->isVisible() == true && outputOrNull->toPlainText().contains("macos-clang-release"_L1);
        },
        WORKSPACE_TIMEOUT);
    INFO(controller.Log().Text().toStdString());
    CHECK(hasProgress == true);
    WaitForPackage(controller, ENGINE_BUILD_TIMEOUT);

    const QJsonArray after = ReadEngineSelections(project);
    REQUIRE(after.size() == 2);
    REQUIRE(after.contains(before.first()) == true);
    const QJsonObject release = (after.first() == before.first() ? after.last() : after.first()).toObject();
    REQUIRE(release.value("flavor"_L1).toString() == "Release"_L1);
    REQUIRE(release.value("target"_L1) == before.first().toObject().value("target"_L1));
    const QDir published(GetCreatedPackage(project, {}));
    REQUIRE(GetSha256(published.filePath("game.zip"_L1)) == published.dirName());
    REQUIRE(QFileInfo::exists(published.filePath("validation.json"_L1)) == true);
    REQUIRE(QTest::qWaitFor([&]() { return outputOrNull->toPlainText().contains(published.dirName()); },
                            WORKSPACE_TIMEOUT) == true);
    outputOrNull->moveCursor(QTextCursor::End);
    CaptureStep(window, "verified-package.png"_L1);
    qInfo().noquote() << "First Person World package verified" << published.dirName();
    REQUIRE(controller.CloseProject() == true);
    window.close();
}

TEST_CASE("Cocoa Release packages the saved switch target, not an unsaved retarget", "[.macos-world-release-journey]")
{
    REQUIRE(QApplication::platformName() == QStringLiteral("cocoa"));
    const QString releaseSdk = qEnvironmentVariable("LUDUS_RELEASE_TEST_SDK");
    REQUIRE(releaseSdk.isEmpty() == false);
    QTemporaryDir temporary;
    REQUIRE(temporary.isValid() == true);
    const QString project = QDir(QFileInfo(temporary.path()).canonicalFilePath()).filePath("Earth Cycle Release"_L1);
    RunFixture({QStringLiteral("write-cycle-project"),
                QStringLiteral("--project"),
                project,
                QStringLiteral("--sdk"),
                releaseSdk,
                QStringLiteral("--target"),
                QStringLiteral("lamp.a")});
    const QString worldPath = QDir(project).filePath("cycle.world.json"_L1);

    ToolingPaths tooling;
    tooling.PythonPath = QStringLiteral(LUDUS_TEST_PYTHON);
    tooling.AdapterPath = QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT "/scripts/python/editor_tool.py");
    tooling.ToolingRoot = QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT);
    tooling.EditorExecutablePath = QStringLiteral(LUDUS_EDITOR_EXECUTABLE);
    // Record the snapshot and spawn each Play launches, then run the real player with them.
    const QString recording = temporary.filePath("play-recording"_L1);
    REQUIRE(QDir().mkpath(recording) == true);
    const QString recorder = temporary.filePath("record-player.sh"_L1);
    {
        QFile script(recorder);
        REQUIRE(script.open(QIODevice::WriteOnly) == true);
        const QByteArray text = "#!/bin/sh\ncp \"$1\" '" + recording.toUtf8() + "/play.luplay'\nprintf %s \"$2\" > '" +
                                recording.toUtf8() + "/spawn.txt'\nexec '" LUDUS_FIRST_PERSON_PLAYER "' \"$@\"\n";
        REQUIRE(script.write(text) == text.size());
        script.close();
        REQUIRE(script.setPermissions(script.permissions() | QFileDevice::ExeOwner) == true);
    }
    tooling.BuiltInPlayerPath = recorder;
    EditorController controller(tooling, nullptr, temporary.filePath("recent.json"_L1));
    MainWindow window(&controller, nullptr, temporary.filePath("workspace.json"_L1));
    window.show();
    REQUIRE(QTest::qWaitForWindowExposed(&window) == true);
    controller.OpenProject(QDir(project).filePath("ludus.project.json"_L1));
    QAction& package = GetPackageAction(window);
    REQUIRE(QTest::qWaitFor([&controller] { return controller.Caps().CanPackage; }, WORKSPACE_TIMEOUT) == true);
    WorldWorkspace* worldOrNull = window.findChild<WorldWorkspace*>();
    REQUIRE(worldOrNull != nullptr);
    REQUIRE(worldOrNull->Open(worldPath) == true);
    REQUIRE(QTest::qWaitFor([worldOrNull] { return worldOrNull->CanSave(); }, WORKSPACE_TIMEOUT) == true);

    // Play From Selected Spawn starts the lookout once and leaves the saved default start, entrance, unchanged.
    const QString startFile = QDir(project).filePath("ludus.start.json"_L1);
    const QString savedStart = GetSha256(startFile);
    REQUIRE(worldOrNull->SelectEntity(QStringLiteral("lookout")) == true);
    worldOrNull->SetPlayMode(PlayMode::SeparateWindow);
    QAction* selectedSpawnOrNull = window.findChild<QAction*>(QStringLiteral("play.selectedSpawn"));
    PlayProgressNotice* noticeOrNull = window.findChild<PlayProgressNotice*>();
    REQUIRE(selectedSpawnOrNull != nullptr);
    REQUIRE(noticeOrNull != nullptr);
    // Opening the project starts a read-only setup check, and macOS reports the fixture's project writes up to about
    // half a second late, which reloads the project and checks it again. Play starts once both are over.
    const auto isReadyToPlay = [&controller, selectedSpawnOrNull] {
        return controller.State().OperationPhase == Phase::Idle && controller.State().Result.Kind != Outcome::None &&
               selectedSpawnOrNull->isEnabled() == true;
    };
    QElapsedTimer settled;
    settled.start();
    REQUIRE(QTest::qWaitFor(
                [&isReadyToPlay, &settled] {
                    if (isReadyToPlay() == false)
                    {
                        settled.restart();
                    }
                    return settled.elapsed() >= FILE_WATCH_SETTLE_MILLISECONDS;
                },
                PLAY_TIMEOUT) == true);
    {
        // Name what Play showed if it never becomes controllable.
        selectedSpawnOrNull->trigger();
        QLabel* statusOrNull = window.findChild<QLabel*>(QStringLiteral("workspaceStatus"));
        REQUIRE(statusOrNull != nullptr);
        QStringList statuses;
        QList<int32> stages;
        const bool isControllable = QTest::qWaitFor(
            [noticeOrNull, statusOrNull, &statuses, &stages] {
                if (statuses.isEmpty() == true || statuses.back() != statusOrNull->text())
                {
                    statuses.append(statusOrNull->text());
                }
                const int32 stage = static_cast<int32>(noticeOrNull->GetStage());
                if (stages.isEmpty() == true || stages.back() != stage)
                {
                    stages.append(stage);
                }
                return noticeOrNull->GetStage() == PlayProgressStage::Controllable;
            },
            PLAY_TIMEOUT);
        QStringList stageNames;
        for (const int32 stage : stages)
        {
            stageNames.append(QString::number(stage));
        }
        INFO("Statuses: " << statuses.join(" | "_L1).toStdString()
                          << "\nPlay stages: " << stageNames.join(QStringLiteral(" ")).toStdString()
                          << "\nPlay message: " << controller.PlayState().Message.toStdString());
        REQUIRE(isControllable == true);
    }
    QPushButton* stopOrNull = noticeOrNull->findChild<QPushButton*>(QStringLiteral("playProgressStop"));
    REQUIRE(stopOrNull != nullptr);
    stopOrNull->click();
    REQUIRE(QTest::qWaitFor(
                [&controller, noticeOrNull] {
                    return controller.State().OperationPhase == Phase::Idle &&
                           noticeOrNull->GetStage() == PlayProgressStage::Hidden;
                },
                PLAY_TIMEOUT) == true);
    {
        QFile launched(QDir(recording).filePath("spawn.txt"_L1));
        REQUIRE(launched.open(QIODevice::ReadOnly) == true);
        CHECK(launched.readAll() == "lookout");
    }
    CHECK(GetSha256(startFile) == savedStart);
    RunFixture({QStringLiteral("verify-play-start"),
                QStringLiteral("--player"),
                QStringLiteral(LUDUS_FIRST_PERSON_PLAYER),
                QStringLiteral("--snapshot"),
                QDir(recording).filePath("play.luplay"_L1),
                QStringLiteral("--spawn"),
                QStringLiteral("lookout")});

    // Revision A: the saved switch targets Lamp A, so Release packages without asking.
    REQUIRE(QTest::qWaitFor(
                [&controller, &package] { return controller.Caps().CanPackage == true && package.isEnabled() == true; },
                WORKSPACE_TIMEOUT) == true);
    const QString revisionA = GetSha256(worldPath);
    QStringList before = ListPackages(project);
    CHECK(PackageFromDialog(window, package, "0.1.0"_L1, releaseSdk, SavePromptAnswer::Cancel) == false);
    WaitForPackage(controller);
    const QString packageA = GetCreatedPackage(project, before);
    const QString archiveA = GetSha256(QDir(packageA).filePath("game.zip"_L1));
    VerifyPackage(packageA, revisionA, "lamp.a"_L1, temporary.filePath("run-a"_L1));

    // Apply an unsaved retarget to Lamp B in the Properties inspector.
    REQUIRE(worldOrNull->SelectEntity(SWITCH) == true);
    QComboBox* targetOrNull = window.findChild<QComboBox*>(QStringLiteral("worldField:onInteract/light"));
    REQUIRE(targetOrNull != nullptr);
    const int32 lampB = targetOrNull->findData(QStringLiteral("lamp.b"));
    REQUIRE(lampB >= 0);
    targetOrNull->setCurrentIndex(lampB);
    REQUIRE(worldOrNull->Apply() == true);
    REQUIRE(worldOrNull->Dirty() == true);
    REQUIRE(GetSwitchTarget(worldPath) == QStringLiteral("lamp.a"));

    // Play starts from the latest applied unsaved edits with no save prompt, shows "Playing unsaved edits", and
    // toggles Lamp B once while Lamp A stays in its initial state. The World file stays at revision A and dirty.
    REQUIRE(worldOrNull->SelectEntity(QStringLiteral("entrance")) == true);
    QPushButton* playOrNull = window.findChild<QPushButton*>(QStringLiteral("worldPlay"));
    QLabel* unsavedOrNull = noticeOrNull->findChild<QLabel*>(QStringLiteral("playProgressUnsaved"));
    REQUIRE(playOrNull != nullptr);
    REQUIRE(unsavedOrNull != nullptr);
    CHECK(AnswerModal("playSaveWorld"_L1, "Cancel"_L1, [playOrNull]() { playOrNull->click(); }) == false);
    REQUIRE(QTest::qWaitFor([noticeOrNull] { return noticeOrNull->GetStage() == PlayProgressStage::Controllable; },
                            PLAY_TIMEOUT) == true);
    CHECK(unsavedOrNull->isHidden() == false);
    CHECK(unsavedOrNull->text() == QStringLiteral("Playing unsaved edits"));
    CHECK(noticeOrNull->IsShowingUnsavedEdits() == true);
    stopOrNull->click();
    REQUIRE(QTest::qWaitFor(
                [&controller, noticeOrNull] {
                    return controller.State().OperationPhase == Phase::Idle &&
                           noticeOrNull->GetStage() == PlayProgressStage::Hidden;
                },
                PLAY_TIMEOUT) == true);
    CHECK(unsavedOrNull->isHidden() == true);
    CHECK(GetSha256(worldPath) == revisionA);
    CHECK(GetSwitchTarget(worldPath) == QStringLiteral("lamp.a"));
    CHECK(worldOrNull->Dirty() == true);
    RunFixture({QStringLiteral("verify-play-start"),
                QStringLiteral("--player"),
                QStringLiteral(LUDUS_FIRST_PERSON_PLAYER),
                QStringLiteral("--snapshot"),
                QDir(recording).filePath("play.luplay"_L1),
                QStringLiteral("--spawn"),
                QStringLiteral("entrance"),
                QStringLiteral("--target"),
                QStringLiteral("lamp.b")});

    // Release asks before saving. Cancel keeps revision A on disk and the earlier archive unchanged.
    before = ListPackages(project);
    CHECK(PackageFromDialog(window, package, "0.2.0"_L1, releaseSdk, SavePromptAnswer::Cancel) == true);
    QTest::qWait(PROMPT_POLL_MILLISECONDS * 4);
    CHECK(controller.State().ActiveJob == 0);
    CHECK(ListPackages(project) == before);
    CHECK(GetSha256(worldPath) == revisionA);
    CHECK(GetSha256(QDir(packageA).filePath("game.zip"_L1)) == archiveA);
    CHECK(worldOrNull->Dirty() == true);

    // Save and Continue writes revision B and packages it beside the untouched revision A package.
    CHECK(PackageFromDialog(window, package, "0.2.0"_L1, releaseSdk, SavePromptAnswer::SaveAndContinue) == true);
    WaitForPackage(controller);
    REQUIRE(worldOrNull->Dirty() == false);
    REQUIRE(GetSwitchTarget(worldPath) == QStringLiteral("lamp.b"));
    const QString revisionB = GetSha256(worldPath);
    CHECK(revisionB != revisionA);
    const QString packageB = GetCreatedPackage(project, before);
    CHECK(GetSha256(QDir(packageA).filePath("game.zip"_L1)) == archiveA);
    VerifyPackage(packageB, revisionB, "lamp.b"_L1, temporary.filePath("run-b"_L1));
    VerifyPackage(packageA, revisionA, "lamp.a"_L1, temporary.filePath("run-a-again"_L1));
    qInfo().noquote() << "World revision A" << revisionA << "archive" << archiveA;
    qInfo().noquote() << "World revision B" << revisionB << "archive"
                      << GetSha256(QDir(packageB).filePath("game.zip"_L1));
    REQUIRE(controller.CloseProject() == true);
    window.close();
}
#endif
