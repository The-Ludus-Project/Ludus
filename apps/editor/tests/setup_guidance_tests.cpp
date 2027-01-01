// Guided first run: setup problems read as what is wrong and what to do, with one primary action, progress
// while it runs and a confirmation when it works. No internal result-code name reaches the screen.

#include "internal/controller.h"
#include "internal/main_window.h"
#include "internal/notice_banner.h"
#include "internal/setup_guidance.h"
#include "internal/state_view.h"
#include "internal/status_readiness.h"
#include "internal/theme_colour.h"
#include "internal/workspace.h"

#include <ludus/foundation/base/types.h>

#include <catch2/catch_test_macros.hpp>

#include <array>

#include <QAbstractButton>
#include <QColor>
#include <QDir>
#include <QFile>
#include <QLabel>
#include <QList>
#include <QPalette>
#include <QProgressBar>
#include <QPushButton>
#include <QStringList>
#include <QTemporaryDir>
#include <QTest>
#include <QToolBar>
#include <QToolButton>

using namespace ludus::editor;
using ludus::foundation::int32;

namespace
{
constexpr int32 SETUP_TIMEOUT_MILLISECONDS = 10000;
constexpr int32 LAST_RESULT_CODE = static_cast<int32>(ResultCode::CleanupUnknown);
/// The settings-file version of a CMake project, the only kind Repair prepares.
constexpr ludus::foundation::uint32 CMAKE_PROJECT_VERSION = 2;

void WriteFile(const QString& path, const QByteArray& bytes)
{
    REQUIRE(QDir().mkpath(QFileInfo(path).absolutePath()));
    QFile file(path);
    REQUIRE(file.open(QIODevice::WriteOnly));
    REQUIRE(file.write(bytes) == bytes.size());
}

/// Every piece of text a person can read in window: labels, buttons and their tooltips.
QStringList CollectVisibleText(const QWidget& window)
{
    QStringList texts;
    for (const QLabel* label : window.findChildren<QLabel*>())
    {
        if (label->isVisible() == true)
        {
            texts << label->text() << label->toolTip();
        }
    }
    for (const QAbstractButton* button : window.findChildren<QAbstractButton*>())
    {
        if (button->isVisible() == true)
        {
            texts << button->text() << button->toolTip();
        }
    }
    return texts;
}

/// A setup adapter that waits briefly, then reports success once a "ready" file sits beside the project and a
/// coded failure until then, the way a real repair first fails and then works.
QByteArray MakeAdapter()
{
    return QByteArrayLiteral(R"py(import json, sys, time
from pathlib import Path
print(json.dumps(dict(protocol=1, type='ready')), flush=True)
request = json.loads(sys.stdin.readline())
time.sleep(0.4)
is_ready = Path(request['project']).with_name('ready').exists()
print(json.dumps(dict(protocol=1, type='result', job=request['job'],
    outcome='success' if is_ready else 'failed', stage='configuring',
    code='Ok' if is_ready else 'MissingTools',
    message='Setup checked' if is_ready else 'MissingTools: slangc was not found',
    cleanup_confirmed=True, exit_code=None, signal=None)), flush=True)
)py");
}
} // namespace

TEST_CASE("Every result code has a plain phrase that names no code", "[editor][setup][guidance]")
{
    for (int32 index = 0; index <= LAST_RESULT_CODE; ++index)
    {
        const ResultCode code = static_cast<ResultCode>(index);
        const QString phrase = DescribeResultCode(code);
        INFO(ResultCodeName(code));
        CHECK(phrase.isEmpty() == false);
        CHECK(ContainsResultCodeName(phrase) == false);
        const SetupGuidance guidance =
            DescribeSetupProblem(QString::fromLatin1(ResultCodeName(code)) + QStringLiteral(": something specific"));
        CHECK(guidance.Headline == phrase + QStringLiteral("."));
        CHECK(guidance.Detail == QStringLiteral("something specific"));
        CHECK(ContainsResultCodeName(guidance.Headline) == false);
        CHECK(ContainsResultCodeName(guidance.Fix) == false);
    }
}

TEST_CASE("A missing base preset identifies the profile and the file to edit", "[editor][setup][guidance]")
{
    const SetupNoticeContent notice =
        DescribeSetupNotice(QStringLiteral("InvalidProject: Missing supported base preset: macos-clang-development. "
                                           "In /sample/CMakePresets.json, add a configurePresets entry."),
                            {});
    CHECK(notice.Headline.contains(QStringLiteral("macos-clang-development")) == true);
    CHECK(notice.Detail.contains(QStringLiteral("CMakePresets.json")) == true);
    CHECK(notice.Details.contains(QStringLiteral("configurePresets")) == true);
    CHECK(notice.IsOpeningSettings == false);
    CHECK(notice.IsActionEnabled == true);

    const SetupNoticeContent blocked =
        DescribeSetupNotice(QStringLiteral("InvalidProject: Missing supported base preset: linux-clang-debug"),
                            QStringLiteral("Save project settings first."));
    CHECK(blocked.Headline.contains(QStringLiteral("linux-clang-debug")) == true);
    CHECK(blocked.IsActionEnabled == false);
    CHECK(blocked.Detail == QStringLiteral("Save project settings first."));
}

TEST_CASE("A missing sample component leads to SDK selection", "[editor][setup][guidance]")
{
    const SetupNoticeContent notice =
        DescribeSetupNotice(QStringLiteral("InvalidProject: SDK lacks required components: ['Behavior']. "
                                           "Select a Behavior-enabled SDK in Project > Repair Project Setup."),
                            {});
    CHECK(notice.Headline.contains(QStringLiteral("Behavior")) == true);
    CHECK(notice.Detail.contains(QStringLiteral("Repair Project Setup")) == true);
    CHECK(notice.IsOpeningSettings == false);
    CHECK(notice.IsActionEnabled == true);
}

TEST_CASE("Setup guidance says what is wrong and whether repair helps", "[editor][setup][guidance]")
{
    const SetupGuidance tools = DescribeSetupProblem(QStringLiteral("MissingTools: slangc was not found"));
    CHECK(tools.Headline == QStringLiteral("Build tools need to be prepared."));
    CHECK(tools.Detail == QStringLiteral("slangc was not found"));
    CHECK(tools.IsRepairable == true);

    const SetupGuidance settings =
        DescribeSetupProblem(QStringLiteral("CMake setup needs attention: InvalidProject: 'preset' must be debug"));
    CHECK(settings.Headline == QStringLiteral("The project's settings file can't be read."));
    CHECK(settings.Detail == QStringLiteral("'preset' must be debug"));
    CHECK(settings.IsRepairable == false);

    // A message that already reads well is kept, with its later lines as the detail.
    const SetupGuidance plain =
        DescribeSetupProblem(QStringLiteral("Rendering tools need preparation.\nslangc was not found."));
    CHECK(plain.Headline == QStringLiteral("Rendering tools need preparation."));
    CHECK(plain.Detail == QStringLiteral("slangc was not found."));
    CHECK(plain.IsRepairable == true);

    CHECK(DescribeSetupProblem(QString()).Headline.isEmpty() == false);
    CHECK(ReplaceResultCodeNames(QStringLiteral("BuildFailed: exit 2")) ==
          DescribeResultCode(ResultCode::BuildFailed) + QStringLiteral(": exit 2"));
    CHECK(ContainsResultCodeName(QStringLiteral("last result: BootstrapStale")) == true);
    CHECK(ContainsResultCodeName(QStringLiteral("Setup needs repair")) == false);
}

TEST_CASE("The setup notice guides a repair from problem to progress to ready", "[editor][setup][notice][guidance]")
{
    QTemporaryDir directory;
    QFile fixture(QStringLiteral(LUDUS_EDITOR_SOURCE_DIR) + QStringLiteral("/tests/fixtures/valid_v2_cmake.json"));
    REQUIRE(fixture.open(QIODevice::ReadOnly));
    const QString descriptor = directory.filePath(QStringLiteral("ludus.project.json"));
    WriteFile(descriptor, fixture.readAll());
    WriteFile(directory.filePath(QStringLiteral("CMakeLists.txt")),
              QByteArrayLiteral("cmake_minimum_required(VERSION 3.29)\n"));
    const QString adapter = directory.filePath(QStringLiteral("setup_adapter.py"));
    WriteFile(adapter, MakeAdapter());
    ToolingPaths tooling;
    tooling.PythonPath = QString::fromUtf8(LUDUS_TEST_PYTHON);
    tooling.AdapterPath = adapter;
    tooling.ToolingRoot = directory.path();
    EditorController controller(tooling);
    MainWindow window(&controller);
    window.show();
    QToolBar* noticeOrNull = window.findChild<QToolBar*>(QStringLiteral("projectSetupNotice"));
    QLabel* headlineOrNull = window.findChild<QLabel*>(QStringLiteral("projectSetupNoticeText"));
    QLabel* detailOrNull = window.findChild<QLabel*>(QStringLiteral("projectSetupNoticeDetail"));
    QProgressBar* progressOrNull = window.findChild<QProgressBar*>(QStringLiteral("projectSetupNoticeProgress"));
    QPushButton* repairOrNull = window.findChild<QPushButton*>(QStringLiteral("projectSetupNoticeRepair"));
    QPushButton* checkOrNull = window.findChild<QPushButton*>(QStringLiteral("projectSetupNoticeCheck"));
    QToolButton* dismissOrNull = window.findChild<QToolButton*>(QStringLiteral("projectSetupNoticeDismiss"));
    REQUIRE(noticeOrNull != nullptr);
    REQUIRE(headlineOrNull != nullptr);
    REQUIRE(detailOrNull != nullptr);
    REQUIRE(progressOrNull != nullptr);
    REQUIRE(repairOrNull != nullptr);
    REQUIRE(checkOrNull != nullptr);
    REQUIRE(dismissOrNull != nullptr);

    // 1. What is wrong, in words, with one primary action.
    controller.OpenProject(descriptor);
    REQUIRE(QTest::qWaitFor(
        [&controller, checkOrNull]() {
            return controller.State().SetupProblem.isEmpty() == false && controller.Caps().CanCloseImmediately &&
                   checkOrNull->isEnabled() == true;
        },
        SETUP_TIMEOUT_MILLISECONDS));
    REQUIRE(noticeOrNull->isVisible() == true);
    CHECK(headlineOrNull->text() == QStringLiteral("Build tools need to be prepared."));
    // One sentence on what to do; the tool's own words wait behind Details, so nothing runs into anything else.
    CHECK(detailOrNull->text() ==
          QStringLiteral("Repair the project to prepare its build tools, then build and run it."));
    CHECK(detailOrNull->text().contains(QStringLiteral("slangc")) == false);
    CHECK(window.findChild<QLabel*>(QStringLiteral("projectSetupNoticeDetails"))
              ->text()
              .contains(QStringLiteral("slangc was not found")) == true);
    CHECK(repairOrNull->isEnabled() == true);
    CHECK(repairOrNull->text() == QStringLiteral("Repair project"));
    CHECK(repairOrNull->isVisible() == true);
    CHECK(repairOrNull->property("visualRole").toString() == QStringLiteral("primary"));
    CHECK(progressOrNull->isVisible() == false);
    for (const QString& text : CollectVisibleText(window))
    {
        INFO(text.toStdString());
        CHECK(ContainsResultCodeName(text) == false);
    }

    // 2. Progress while it runs: no second action to press, a bar and the step in words.
    WriteFile(directory.filePath(QStringLiteral("ready")), QByteArrayLiteral("1"));
    controller.SetupProject(QString(), QString(), false, true);
    CHECK(headlineOrNull->text() == QStringLiteral("Repairing your project…"));
    CHECK(progressOrNull->isVisible() == true);
    CHECK(repairOrNull->isVisible() == false);
    CHECK(checkOrNull->isVisible() == false);
    CHECK(detailOrNull->text().isEmpty() == false);
    CHECK(ContainsResultCodeName(detailOrNull->text()) == false);

    // 3. Success says so, and goes away on its own (or when dismissed).
    REQUIRE(QTest::qWaitFor(
        [&controller, progressOrNull]() {
            return controller.Caps().CanCloseImmediately && progressOrNull->isVisible() == false;
        },
        SETUP_TIMEOUT_MILLISECONDS));
    CHECK(controller.State().SetupProblem.isEmpty() == true);
    CHECK(noticeOrNull->isVisible() == true);
    CHECK(headlineOrNull->text() == QStringLiteral("Your project is ready."));
    CHECK(repairOrNull->isVisible() == false);
    CHECK(dismissOrNull->isVisible() == true);
    dismissOrNull->click();
    CHECK(noticeOrNull->isVisible() == false);
}

TEST_CASE("Changed SDK or tool inputs offer a repair, not the settings file", "[editor][setup][guidance]")
{
    // The setup check reports a stale recorded setup as BootstrapStale; it used to say InvalidProject, which named
    // an unreadable settings file and offered only Open Project Settings, a page that cannot refresh the setup.
    const SetupGuidance stale = DescribeSetupProblem(
        QStringLiteral("BootstrapStale: SDK or tool inputs changed; run repair to refresh presets and caches"));
    CHECK(stale.Headline == QStringLiteral("This project's build setup is out of date."));
    CHECK(stale.Detail == QStringLiteral("SDK or tool inputs changed; run repair to refresh presets and caches"));
    CHECK(stale.PlainCause == QStringLiteral("Ludus or its build tools changed since this project was set up."));
    CHECK(stale.IsRepairable == true);
    CHECK(stale.IsOutOfDate == true);
    CHECK(stale.StatusPhrase == QStringLiteral("Setup is out of date"));

    QTemporaryDir directory;
    QFile fixture(QStringLiteral(LUDUS_EDITOR_SOURCE_DIR) + QStringLiteral("/tests/fixtures/valid_v2_cmake.json"));
    REQUIRE(fixture.open(QIODevice::ReadOnly));
    const QString descriptor = directory.filePath(QStringLiteral("ludus.project.json"));
    WriteFile(descriptor, fixture.readAll());
    EditorController controller(ToolingPaths{});
    MainWindow window(&controller);
    window.show();
    controller.OpenProject(descriptor);
    QCoreApplication::processEvents();
    controller.ReportProjectSetupProblem(
        QStringLiteral("BootstrapStale: SDK or tool inputs changed; run repair to refresh presets and caches"));
    QCoreApplication::processEvents();
    QPushButton* primaryOrNull = window.findChild<QPushButton*>(QStringLiteral("projectSetupNoticeRepair"));
    QLabel* headlineOrNull = window.findChild<QLabel*>(QStringLiteral("projectSetupNoticeText"));
    REQUIRE(primaryOrNull != nullptr);
    REQUIRE(headlineOrNull != nullptr);
    CHECK(headlineOrNull->text() == QStringLiteral("This project's build setup is out of date."));
    CHECK(primaryOrNull->text() == QStringLiteral("Update setup"));
    CHECK(window.findChild<NoticeBanner*>(QStringLiteral("projectSetupNotice"))->GetSeverity() == NoticeSeverity::Info);
    CHECK(primaryOrNull->property("opensSettings").toBool() == false);
    // Update setup is the fix, so it is enabled, primary, and says what pressing it does.
    CHECK(primaryOrNull->isEnabled() == true);
    CHECK(primaryOrNull->property("visualRole").toString() == QStringLiteral("primary"));
    CHECK(primaryOrNull->toolTip().contains(QStringLiteral("builds and tests the project")) == true);
    QToolBar* noticeOrNull = window.findChild<QToolBar*>(QStringLiteral("projectSetupNotice"));
    REQUIRE(noticeOrNull != nullptr);
    CHECK(noticeOrNull->autoFillBackground() == true);
    // A routine update is information, not a warning: the raised surface, not the warning one.
    CHECK(noticeOrNull->palette().color(QPalette::Window) == GetThemeQColour(design::ThemeColour::SurfaceRaised));
    QLabel* statusOrNull = window.findChild<QLabel*>(QStringLiteral("workspaceStatus"));
    QToolButton* readinessOrNull = window.findChild<QToolButton*>(QStringLiteral("projectReadiness"));
    REQUIRE(statusOrNull != nullptr);
    REQUIRE(readinessOrNull != nullptr);
    // The status line says what the Editor is doing; project readiness is its own item.
    CHECK(statusOrNull->text().contains(QStringLiteral("Setup")) == false);
    CHECK(readinessOrNull->text() == QStringLiteral("Setup is out of date"));
    CHECK(readinessOrNull->isVisible() == true);
}

TEST_CASE("A settings problem offers Project Settings, not a repair that cannot help", "[editor][setup][guidance]")
{
    QTemporaryDir directory;
    QFile fixture(QStringLiteral(LUDUS_EDITOR_SOURCE_DIR) + QStringLiteral("/tests/fixtures/valid_v2_cmake.json"));
    REQUIRE(fixture.open(QIODevice::ReadOnly));
    const QString descriptor = directory.filePath(QStringLiteral("ludus.project.json"));
    WriteFile(descriptor, fixture.readAll());
    EditorController controller(ToolingPaths{});
    MainWindow window(&controller);
    window.show();
    controller.OpenProject(descriptor);
    QCoreApplication::processEvents();
    controller.ReportProjectSetupProblem(QStringLiteral("InvalidProject: 'preset' must be linux-clang-debug"));
    QCoreApplication::processEvents();
    QToolBar* noticeOrNull = window.findChild<QToolBar*>(QStringLiteral("projectSetupNotice"));
    QPushButton* primaryOrNull = window.findChild<QPushButton*>(QStringLiteral("projectSetupNoticeRepair"));
    QLabel* headlineOrNull = window.findChild<QLabel*>(QStringLiteral("projectSetupNoticeText"));
    REQUIRE(noticeOrNull != nullptr);
    REQUIRE(primaryOrNull != nullptr);
    REQUIRE(headlineOrNull != nullptr);
    CHECK(noticeOrNull->isVisible() == true);
    CHECK(headlineOrNull->text() == QStringLiteral("The project's settings file can't be read."));
    CHECK(primaryOrNull->text() == QStringLiteral("Open Project Settings"));
    for (const QString& text : CollectVisibleText(window))
    {
        INFO(text.toStdString());
        CHECK(ContainsResultCodeName(text) == false);
    }
}

TEST_CASE("The Start Page explains a project that could not be opened", "[editor][setup][welcome][guidance]")
{
    QTemporaryDir directory;
    const QString descriptor = directory.filePath(QStringLiteral("ludus.project.json"));
    WriteFile(descriptor, QByteArrayLiteral("{ not json"));
    EditorController controller(ToolingPaths{});
    MainWindow window(&controller);
    window.show();
    StateView* problemOrNull = window.findChild<StateView*>(QStringLiteral("welcomeProblem"));
    REQUIRE(problemOrNull != nullptr);
    CHECK(problemOrNull->isVisible() == false);
    controller.OpenProject(descriptor);
    QCoreApplication::processEvents();
    REQUIRE(problemOrNull->isVisible() == true);
    const StateViewContent& content = problemOrNull->GetContent();
    CHECK(content.Message == QStringLiteral("That project couldn't be opened."));
    CHECK(content.Cause.isEmpty() == false);
    CHECK(content.Fix.isEmpty() == false);
    CHECK(content.ActionLabel == QStringLiteral("Choose Another Project…"));
    CHECK(ContainsResultCodeName(content.Message) == false);
    CHECK(ContainsResultCodeName(content.Cause) == false);
    CHECK(ContainsResultCodeName(content.Fix) == false);
    for (const QString& text : CollectVisibleText(window))
    {
        INFO(text.toStdString());
        CHECK(ContainsResultCodeName(text) == false);
    }
}

TEST_CASE("The setup banner says what Repair will do, and why it can't start when it can't",
          "[editor][setup][notice][guidance]")
{
    const QString stale =
        QStringLiteral("BootstrapStale: SDK or tool inputs changed; run repair to refresh presets and caches");

    // Repair can start: the cause in plain words, then what pressing the button does, and the button is enabled.
    const SetupNoticeContent ready = DescribeSetupNotice(stale, QString());
    CHECK(ready.Headline == QStringLiteral("This project's build setup is out of date."));
    CHECK(ready.Detail ==
          QStringLiteral("Update the build settings to build and run this project with the current Ludus."));
    CHECK(ready.Severity == NoticeSeverity::Info);
    // The cause and the tools' own message sit in the details, each once, without a code name.
    CHECK(ready.Details.contains(QStringLiteral("Ludus or its build tools changed since this project was set up.")) ==
          true);
    CHECK(ready.Details.contains(QStringLiteral("From the setup check: SDK or tool inputs changed")) == true);
    CHECK(ready.ActionLabel == QStringLiteral("Update setup"));
    CHECK(ready.IsOutOfDate == true);
    CHECK(ready.StatusPhrase == QStringLiteral("Setup is out of date"));
    CHECK(ready.IsActionEnabled == true);
    CHECK(ready.IsOpeningSettings == false);
    CHECK(ready.ActionTooltip.contains(QStringLiteral("builds and tests the project")) == true);
    // The tools' own message stays reachable in the tooltip, without its code name.
    CHECK(ready.Tooltip.contains(QStringLiteral("refresh presets and caches")) == true);
    for (const QString& text : {ready.Headline, ready.Detail, ready.Tooltip, ready.ActionLabel, ready.ActionTooltip})
    {
        INFO(text.toStdString());
        CHECK(ContainsResultCodeName(text) == false);
    }

    // Repair can't start yet: the reason replaces the promise, in the line and on the button.
    const QString blocker = QStringLiteral("Save project settings first; repair works from the saved settings.");
    const SetupNoticeContent blocked = DescribeSetupNotice(stale, blocker);
    CHECK(blocked.IsActionEnabled == false);
    CHECK(blocked.ActionLabel == QStringLiteral("Update setup"));
    CHECK(blocked.ActionTooltip == blocker);
    CHECK(blocked.Detail == blocker);
    CHECK(blocked.Tooltip.contains(blocker) == true);

    // A problem repair cannot fix offers Project Settings, which is always available.
    const SetupNoticeContent settings =
        DescribeSetupNotice(QStringLiteral("InvalidProject: 'preset' must be linux-clang-debug"), blocker);
    CHECK(settings.ActionLabel == QStringLiteral("Open Project Settings"));
    CHECK(settings.IsActionEnabled == true);
    CHECK(settings.IsOpeningSettings == true);
    CHECK(settings.Severity == NoticeSeverity::Error);
    // The tool's message ("'preset' must be ...") is not glued in front of the instruction.
    CHECK(settings.Detail == QStringLiteral("Open Project Settings to correct the file, then check again."));
    CHECK(settings.Details.contains(QStringLiteral("'preset' must be linux-clang-debug")) == true);
}

TEST_CASE("Every reason Repair can't start has words, and none when it can", "[editor][setup][notice][guidance]")
{
    WorkspaceState state;
    state.Document = DocumentState::ProjectLoaded;
    state.HasSaved = true;
    state.Saved.Version = CMAKE_PROJECT_VERSION;
    state.Saved.ProviderKind = Provider::Cmake;
    state.Draft = state.Saved;
    RepairGate gate;
    gate.IsRepairAllowed = true;
    CHECK(GetRepairBlocker(state, gate).isEmpty() == true);
    // Even an otherwise blocked state says nothing when the controller allows the repair.
    WorkspaceState dirty = state;
    dirty.Draft.Name = QStringLiteral("Edited");
    CHECK(GetRepairBlocker(dirty, gate).isEmpty() == true);

    gate.IsRepairAllowed = false;
    CHECK(GetRepairBlocker(dirty, gate).contains(QStringLiteral("Save project settings")) == true);

    WorkspaceState busy = state;
    busy.OperationPhase = Phase::Building;
    CHECK(GetRepairBlocker(busy, gate).contains(QStringLiteral("current task finishes")) == true);
    WorkspaceState stopping = state;
    stopping.OperationPhase = Phase::Stopping;
    CHECK(GetRepairBlocker(stopping, gate).contains(QStringLiteral("has stopped")) == true);
    WorkspaceState cleanup = state;
    cleanup.OperationPhase = Phase::CleanupUnknown;
    CHECK(GetRepairBlocker(cleanup, gate).contains(QStringLiteral("cleanup is confirmed")) == true);
    WorkspaceState closed = state;
    closed.Document = DocumentState::NoProject;
    CHECK(GetRepairBlocker(closed, gate).contains(QStringLiteral("Open the project")) == true);
    WorkspaceState otherBuild = state;
    otherBuild.Saved.ProviderKind = Provider::Ludus;
    otherBuild.Draft = otherBuild.Saved;
    CHECK(GetRepairBlocker(otherBuild, gate).contains(QStringLiteral("CMake")) == true);

    RepairGate playing = gate;
    playing.IsPlaySessionActive = true;
    CHECK(GetRepairBlocker(state, playing).contains(QStringLiteral("play session")) == true);
    RepairGate browser = gate;
    browser.IsBrowser = true;
    CHECK(GetRepairBlocker(state, browser).contains(QStringLiteral("desktop editor")) == true);
    // A state with no named reason still explains itself rather than leaving a silent grey button.
    CHECK(GetRepairBlocker(state, gate).isEmpty() == false);
}

TEST_CASE("The banner's Repair button is enabled whenever repair can start, and explains itself when not",
          "[editor][setup][notice][guidance]")
{
    QTemporaryDir directory;
    QFile fixture(QStringLiteral(LUDUS_EDITOR_SOURCE_DIR) + QStringLiteral("/tests/fixtures/valid_v2_cmake.json"));
    REQUIRE(fixture.open(QIODevice::ReadOnly));
    const QString descriptor = directory.filePath(QStringLiteral("ludus.project.json"));
    WriteFile(descriptor, fixture.readAll());
    EditorController controller(ToolingPaths{});
    MainWindow window(&controller);
    window.show();
    controller.OpenProject(descriptor);
    QCoreApplication::processEvents();
    controller.ReportProjectSetupProblem(
        QStringLiteral("BootstrapStale: SDK or tool inputs changed; run repair to refresh presets and caches"));
    QCoreApplication::processEvents();
    QPushButton* repairOrNull = window.findChild<QPushButton*>(QStringLiteral("projectSetupNoticeRepair"));
    QLabel* detailOrNull = window.findChild<QLabel*>(QStringLiteral("projectSetupNoticeDetail"));
    REQUIRE(repairOrNull != nullptr);
    REQUIRE(detailOrNull != nullptr);
    REQUIRE(controller.Caps().CanProjectSetup == true);
    CHECK(repairOrNull->isEnabled() == true);
    CHECK(detailOrNull->text().contains(QStringLiteral("Update the build settings")) == true);

    ProjectDescriptor draft = controller.State().Draft;
    draft.Name = QStringLiteral("Changed project settings");
    controller.EditDraft(draft);
    QCoreApplication::processEvents();
    CHECK(repairOrNull->isEnabled() == false);
    CHECK(repairOrNull->toolTip().contains(QStringLiteral("Save project settings")) == true);
    CHECK(detailOrNull->text().contains(QStringLiteral("Save project settings")) == true);

    controller.UndoProjectEdit();
    QCoreApplication::processEvents();
    CHECK(repairOrNull->isEnabled() == true);
    CHECK(repairOrNull->toolTip().contains(QStringLiteral("Save project settings")) == false);
}

TEST_CASE("Setup copy is composed as whole sentences and never says an instruction twice",
          "[editor][setup][notice][guidance]")
{
    // The setup check's own message for a project with no recorded setup. It used to run into the next sentence with
    // no full stop and repeat the menu path the banner's button already offers.
    const QString missing =
        QStringLiteral("MissingTools: Project setup is missing; use Project > Repair Project Setup");
    const SetupNoticeContent notice = DescribeSetupNotice(missing, QString());
    CHECK(notice.Headline == QStringLiteral("Project setup is incomplete."));
    CHECK(notice.Detail == QStringLiteral("Repair the build settings to build and run this project."));
    CHECK(notice.ActionLabel == QStringLiteral("Repair project"));
    CHECK(notice.IsActionEnabled == true);
    CHECK(notice.Severity == NoticeSeverity::Warning);
    CHECK(notice.IsOutOfDate == false);
    // The visible lines carry neither the tool's wording nor its menu path; the details keep both.
    CHECK(notice.Headline.contains(QStringLiteral("Repair Project Setup")) == false);
    CHECK(notice.Detail.contains(QStringLiteral("Repair Project Setup")) == false);
    CHECK(notice.Detail.contains(QStringLiteral("refreshes")) == false);
    CHECK(notice.Details.contains(QStringLiteral("From the setup check: Project setup is missing; use Project > "
                                                 "Repair Project Setup")) == true);
    CHECK(notice.Details.contains(QStringLiteral("Building, launching and debugging the game need a working setup; "
                                                 "editing worlds and content does not.")) == true);
    CHECK(notice.Tooltip.startsWith(notice.Headline) == true);
    CHECK(ContainsResultCodeName(notice.Details) == false);
    CHECK(DescribeSetupProblem(missing).StatusPhrase == QStringLiteral("Setup needs repair"));
    // A tool that is not found is still about tools.
    CHECK(DescribeSetupNotice(QStringLiteral("MissingTools: slangc was not found"), QString()).Headline ==
          QStringLiteral("Build tools need to be prepared."));

    // A message that already reads well: its first sentence is the headline and the rest is detail, so the banner
    // does not put a second instruction beside its own button.
    const SetupNoticeContent plain = DescribeSetupNotice(
        QStringLiteral("Rendering tools need preparation. Choose Project > Repair Project Setup to prepare them "
                       "automatically."),
        QString());
    CHECK(plain.Headline == QStringLiteral("Rendering tools need preparation."));
    CHECK(plain.Detail.contains(QStringLiteral("Choose")) == false);
    CHECK(plain.Details.contains(QStringLiteral("Choose Project > Repair Project Setup to prepare them "
                                                "automatically.")) == true);

    // A fragment with no punctuation becomes a sentence; one that is a sentence is left alone.
    CHECK(DescribeSetupProblem(QStringLiteral("sdk or tool inputs changed; run repair")).Headline ==
          QStringLiteral("Sdk or tool inputs changed; run repair."));
    CHECK(MakeSentence(QStringLiteral("  it changed ")) == QStringLiteral("It changed."));
    CHECK(MakeSentence(QStringLiteral("Done!")) == QStringLiteral("Done!"));
    CHECK(MakeSentence(QStringLiteral("Working…")) == QStringLiteral("Working…"));
    CHECK(MakeSentence(QString()).isEmpty() == true);
    CHECK(JoinSentences(QStringLiteral("the tools changed"), QStringLiteral("Repair them")) ==
          QStringLiteral("The tools changed. Repair them."));
    CHECK(JoinSentences(QString(), QStringLiteral("Repair them.")) == QStringLiteral("Repair them."));
    CHECK(JoinSentences(QStringLiteral("Repair them."), QString()) == QStringLiteral("Repair them."));
}

TEST_CASE("The setup banner is a reusable notice with severity, ordered actions and expandable details",
          "[editor][setup][notice][layout]")
{
    NoticeBanner banner(QStringLiteral("testNotice"), QStringLiteral("Test notice"));
    QPushButton* primaryOrNull = banner.AddAction(QStringLiteral("testNoticePrimary"), QStringLiteral("Fix it"));
    QPushButton* secondaryOrNull = banner.AddAction(QStringLiteral("testNoticeSecondary"), QStringLiteral("Check"));
    REQUIRE(primaryOrNull != nullptr);
    REQUIRE(secondaryOrNull != nullptr);
    CHECK(primaryOrNull->property("visualRole").toString() == QStringLiteral("primary"));
    CHECK(secondaryOrNull->property("visualRole").isValid() == false);

    // Every banner puts its actions in the same place: primary, secondary, then Details, then dismiss.
    const QList<QWidget*> order = banner.GetActionOrder();
    REQUIRE(order.size() == 4);
    CHECK(order.at(0) == primaryOrNull);
    CHECK(order.at(1) == secondaryOrNull);
    CHECK(order.at(2) == banner.GetDetailsToggle());
    CHECK(order.at(3) == banner.GetDismiss());

    // Each severity has its own surface and icon, drawn from the theme tokens.
    constexpr std::array<NoticeSeverity, 4> SEVERITIES = {NoticeSeverity::Info,
                                                          NoticeSeverity::Success,
                                                          NoticeSeverity::Warning,
                                                          NoticeSeverity::Error};
    QList<QColor> surfaces;
    for (const NoticeSeverity severity : SEVERITIES)
    {
        banner.SetSeverity(severity);
        CHECK(banner.GetSeverity() == severity);
        CHECK(banner.autoFillBackground() == true);
        CHECK(banner.palette().color(QPalette::Window) == GetNoticeColours(severity).Surface);
        CHECK(surfaces.contains(GetNoticeColours(severity).Surface) == false);
        surfaces.append(GetNoticeColours(severity).Surface);
    }
    CHECK(GetNoticeColours(NoticeSeverity::Warning).Surface ==
          GetThemeQColour(design::ThemeColour::StatusWarningSurface));
    CHECK(GetNoticeColours(NoticeSeverity::Error).Surface == GetThemeQColour(design::ThemeColour::StatusDangerSurface));
    CHECK(GetNoticeIcon(NoticeSeverity::Info) == EditorIcon::Information);
    CHECK(GetNoticeIcon(NoticeSeverity::Success) == EditorIcon::Validate);
    CHECK(GetNoticeIcon(NoticeSeverity::Warning) == EditorIcon::Warning);
    CHECK(GetNoticeIcon(NoticeSeverity::Error) == EditorIcon::Error);

    // Details stay out of the way until asked for, and the toggle says which way it will go.
    banner.SetHeadline(QStringLiteral("Something is wrong."));
    banner.SetDetail(QStringLiteral("Fix it to continue."));
    banner.show();
    CHECK(banner.GetDetailsToggle()->isVisible() == false);
    banner.SetDetails(QStringLiteral("The technical reason."));
    CHECK(banner.GetDetailsToggle()->isVisible() == true);
    CHECK(banner.GetDetailsLabel()->isVisible() == false);
    CHECK(banner.IsDetailsExpanded() == false);
    banner.GetDetailsToggle()->click();
    CHECK(banner.IsDetailsExpanded() == true);
    CHECK(banner.GetDetailsLabel()->isVisible() == true);
    CHECK(banner.GetDetailsLabel()->text() == QStringLiteral("The technical reason."));
    banner.GetDetailsToggle()->click();
    CHECK(banner.GetDetailsLabel()->isVisible() == false);
    banner.SetDetails(QString());
    CHECK(banner.GetDetailsToggle()->isVisible() == false);

    // A narrow banner shortens the detail with an ellipsis and keeps its full text.
    banner.SetDetail(QStringLiteral("A long sentence that cannot fit in a very narrow notification bar at all."));
    banner.resize(QSize(360, banner.sizeHint().height()));
    QCoreApplication::processEvents();
    CHECK(banner.GetDetail()->text() ==
          QStringLiteral("A long sentence that cannot fit in a very narrow notification bar at all."));
    CHECK(primaryOrNull->geometry().right() <= banner.GetDismiss()->geometry().left());
}

TEST_CASE("A missing project setup reads as one warning with Repair, Check again and Dismiss, at several widths",
          "[editor][setup][notice][layout]")
{
    QTemporaryDir directory;
    QFile fixture(QStringLiteral(LUDUS_EDITOR_SOURCE_DIR) + QStringLiteral("/tests/fixtures/valid_v2_cmake.json"));
    REQUIRE(fixture.open(QIODevice::ReadOnly));
    const QString descriptor = directory.filePath(QStringLiteral("ludus.project.json"));
    WriteFile(descriptor, fixture.readAll());
    EditorController controller(ToolingPaths{});
    MainWindow window(&controller);
    window.show();
    controller.OpenProject(descriptor);
    QCoreApplication::processEvents();
    controller.ReportProjectSetupProblem(
        QStringLiteral("MissingTools: Project setup is missing; use Project > Repair Project Setup"));
    QCoreApplication::processEvents();
    NoticeBanner* noticeOrNull = window.findChild<NoticeBanner*>(QStringLiteral("projectSetupNotice"));
    QPushButton* repairOrNull = window.findChild<QPushButton*>(QStringLiteral("projectSetupNoticeRepair"));
    QPushButton* checkOrNull = window.findChild<QPushButton*>(QStringLiteral("projectSetupNoticeCheck"));
    QToolButton* dismissOrNull = window.findChild<QToolButton*>(QStringLiteral("projectSetupNoticeDismiss"));
    QLabel* headlineOrNull = window.findChild<QLabel*>(QStringLiteral("projectSetupNoticeText"));
    QLabel* detailOrNull = window.findChild<QLabel*>(QStringLiteral("projectSetupNoticeDetail"));
    QToolButton* readinessOrNull = window.findChild<QToolButton*>(QStringLiteral("projectReadiness"));
    REQUIRE(noticeOrNull != nullptr);
    REQUIRE(repairOrNull != nullptr);
    REQUIRE(checkOrNull != nullptr);
    REQUIRE(dismissOrNull != nullptr);
    REQUIRE(headlineOrNull != nullptr);
    REQUIRE(detailOrNull != nullptr);
    REQUIRE(readinessOrNull != nullptr);
    CHECK(noticeOrNull->GetSeverity() == NoticeSeverity::Warning);
    CHECK(headlineOrNull->text() == QStringLiteral("Project setup is incomplete."));
    CHECK(detailOrNull->text() == QStringLiteral("Repair the build settings to build and run this project."));
    CHECK(repairOrNull->text() == QStringLiteral("Repair project"));
    CHECK(checkOrNull->text() == QStringLiteral("Check again"));
    CHECK(readinessOrNull->text() == QStringLiteral("Setup needs repair"));
    CHECK(window.findChild<QLabel*>(QStringLiteral("workspaceStatus"))->text().contains(QStringLiteral("Setup")) ==
          false);
    CHECK(noticeOrNull->palette().color(QPalette::Window) ==
          GetThemeQColour(design::ThemeColour::StatusWarningSurface));
    for (const QSize size : {QSize(1280, 720), QSize(1024, 640), QSize(800, 600)})
    {
        window.resize(size);
        QCoreApplication::processEvents();
        INFO(size.width());
        // Every control is whole inside the banner and in the same order, whatever the window's width.
        CHECK(noticeOrNull->isVisible() == true);
        for (const QWidget* widget : {static_cast<const QWidget*>(repairOrNull),
                                      static_cast<const QWidget*>(checkOrNull),
                                      static_cast<const QWidget*>(dismissOrNull)})
        {
            const QRect inWindow(widget->mapTo(&window, QPoint(0, 0)), widget->size());
            CHECK(window.rect().contains(inWindow) == true);
        }
        CHECK(repairOrNull->geometry().right() < checkOrNull->geometry().left());
        CHECK(checkOrNull->geometry().right() < dismissOrNull->geometry().left());
        CHECK(headlineOrNull->geometry().right() <= repairOrNull->geometry().left());
    }
}
