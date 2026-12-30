// Offscreen tests for EditorController action validation and failure handling
// (design 5, 6, 9; E05/E09/E12). These do not launch real tools; the tool
// lifecycle is covered by the Python real-process suite. Here we verify that
// open/edit/save/reload/close and capability gating behave correctly, that a
// failed Save keeps the dirty draft, and that Copy Job Details is bounded and
// telemetry-free.

#include "internal/controller.h"
#include "internal/main_window.h"
#include "internal/project_store.h"
#include "internal/target_platforms.h"

#include <ludus/foundation/base/types.h>

#include <catch2/catch_test_macros.hpp>

#include <QAction>
#include <QCheckBox>
#include <QCoreApplication>
#include <QDeadlineTimer>
#include <QDialog>
#include <QDir>
#include <QEvent>
#include <QFile>
#include <QFileInfo>
#include <QLabel>
#include <QMenu>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QProcess>
#include <QPushButton>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QTextStream>
#include <QToolButton>

using namespace ludus::editor;

namespace
{
// Upper bound for one Python adapter round trip (interpreter start, CMake
// preset inspection, exit). The adapter needs well under a second of CPU, but
// on a shared 10-core macOS host at load 46-48 a read-only setup probe took
// 6.4 s and the next one missed a 10 s bound. Waits return as soon as their
// condition holds, so this bound only decides when a hung adapter fails.
// Waits use QTest::qWaitFor under a Catch2 assertion: a QtTest QTRY_* macro
// returns silently from a Catch2 case on failure and skips the later checks.
constexpr ludus::foundation::int32 ADAPTER_WAIT_MILLISECONDS = 60000;

ToolingPaths NoTooling()
{
    ToolingPaths tooling;
    tooling.PythonPath = QStringLiteral("/nonexistent/python");
    tooling.AdapterPath = QStringLiteral("/nonexistent/editor_tool.py");
    tooling.ToolingRoot = QStringLiteral("/nonexistent");
    return tooling;
}

QString WriteDescriptor(QTemporaryDir& dir, const QByteArray& bytes)
{
    const QString path = dir.filePath(QStringLiteral("ludus.project.json"));
    QFile file(path);
    REQUIRE(file.open(QIODevice::WriteOnly));
    file.write(bytes);
    file.close();
    return path;
}

ToolingPaths AvailableTooling()
{
    const QString root = QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT);
    ToolingPaths tooling;
    tooling.PythonPath = QString::fromUtf8(LUDUS_TEST_PYTHON);
    tooling.AdapterPath = QDir(root).filePath(QStringLiteral("scripts/python/editor_tool.py"));
    tooling.ToolingRoot = root;
    return tooling;
}

void WriteCMakeProject(const QString& directory, bool withTestPreset)
{
    QFile cmakelists(QDir(directory).filePath(QStringLiteral("CMakeLists.txt")));
    REQUIRE(cmakelists.open(QIODevice::WriteOnly));
    cmakelists.close();

    const QByteArray testPresets =
        withTestPreset
            ? QByteArrayLiteral(
                  ",\"testPresets\":[{\"name\":\"linux-clang-debug\",\"configurePreset\":\"linux-clang-debug\"}]")
            : QByteArray{};
    QFile presets(QDir(directory).filePath(QStringLiteral("CMakePresets.json")));
    REQUIRE(presets.open(QIODevice::WriteOnly));
    presets.write(QByteArrayLiteral("{\"version\":6,\"configurePresets\":[{\"name\":\"linux-clang-debug\","
                                    "\"generator\":\"Ninja\",\"binaryDir\":\"${sourceDir}/out/build/"
                                    "linux-clang-debug\"}],\"buildPresets\":[{\"name\":\"linux-clang-debug\","
                                    "\"configurePreset\":\"linux-clang-debug\"}]") +
                  testPresets + QByteArrayLiteral("}"));
    presets.close();
}

QByteArray ValidDescriptor()
{
    return QByteArrayLiteral("{\n  \"version\": 1,\n  \"name\": \"demo\",\n  \"provider\": \"cmake\",\n"
                             "  \"source_dir\": \".\",\n  \"preset\": \"linux-clang-debug\",\n  \"target\": \"app\",\n"
                             "  \"run\": {\n    \"cwd\": \".\",\n    \"args\": []\n  }\n}\n");
}
QByteArray MakePlayDescriptor()
{
#if defined(Q_OS_WIN)
    return QByteArrayLiteral(R"json({"version":2,"name":"demo","provider":"cmake",
"source_dir":".","preset":"windows-msvc-debug","target":"app","run":{"cwd":".","args":[]},
"engine":{"version":"0.1.0"}})json");
#else
    return ValidDescriptor();
#endif
}
} // namespace

TEST_CASE("Open loads a project and executes no project code", "[editor][controller]")
{
    QTemporaryDir dir;
    const QString path = WriteDescriptor(dir, ValidDescriptor());
    EditorController controller(NoTooling());
    QSignalSpy spy(&controller, &EditorController::StateChanged);
    controller.OpenProject(path);
    CHECK(controller.State().Document == DocumentState::ProjectLoaded);
    CHECK(controller.State().Saved.Name == QStringLiteral("demo"));
    CHECK_FALSE(controller.State().Dirty());
    CHECK(spy.count() >= 1);
}

TEST_CASE("Open reports a valid CMake setup using read-only preset inspection", "[editor][controller][setup]")
{
    QTemporaryDir dir;
    const QString descriptor = WriteDescriptor(dir, ValidDescriptor());
    WriteCMakeProject(dir.path(), true);
    EditorController controller(AvailableTooling());
    controller.OpenProject(descriptor);
    const bool ready = QTest::qWaitFor(
        [&controller] { return controller.State().SetupStatus.contains(QStringLiteral("CMake setup ready")); },
        ADAPTER_WAIT_MILLISECONDS);
    INFO(controller.State().SetupStatus.toStdString());
    REQUIRE(ready);
    // A terminal result is provisional until the one-shot adapter exits.
    REQUIRE(QTest::qWaitFor([&controller] { return controller.Caps().CanOpen; }, ADAPTER_WAIT_MILLISECONDS));
    CHECK_FALSE(QFileInfo(QDir(dir.path()).filePath(QStringLiteral("out"))).exists());
}

TEST_CASE("Open reports a stale CMake cache without rewriting it", "[editor][controller][setup]")
{
    QTemporaryDir dir;
    const QString descriptor = WriteDescriptor(dir, ValidDescriptor());
    WriteCMakeProject(dir.path(), true);
    const QString build = QDir(dir.path()).filePath(QStringLiteral("out/build/linux-clang-debug"));
    REQUIRE(QDir().mkpath(build));
    const QString cachePath = QDir(build).filePath(QStringLiteral("CMakeCache.txt"));
    QFile cache(cachePath);
    REQUIRE(cache.open(QIODevice::WriteOnly));
    cache.write(QByteArrayLiteral("CMAKE_GENERATOR:INTERNAL=Ninja\nCMAKE_MAKE_PROGRAM:FILEPATH=/moved/tools/ninja\n"));
    cache.close();
    QFile original(cachePath);
    REQUIRE(original.open(QIODevice::ReadOnly));
    const QByteArray before = original.readAll();
    original.close();

    EditorController controller(AvailableTooling());
    controller.OpenProject(descriptor);
    const bool stale = QTest::qWaitFor(
        [&controller] { return controller.State().SetupStatus.contains(QStringLiteral("stale CMake cache")); },
        ADAPTER_WAIT_MILLISECONDS);
    INFO(controller.State().SetupStatus.toStdString());
    REQUIRE(stale);
    REQUIRE(QTest::qWaitFor([&controller] { return controller.Caps().CanOpen; }, ADAPTER_WAIT_MILLISECONDS));
    QFile after(cachePath);
    REQUIRE(after.open(QIODevice::ReadOnly));
    CHECK(after.readAll() == before);
}

TEST_CASE("A failed open leaves the previous workspace intact", "[editor][controller]")
{
    QTemporaryDir dir;
    const QString good = WriteDescriptor(dir, ValidDescriptor());
    EditorController controller(NoTooling());
    controller.OpenProject(good);
    const WorkspaceState before = controller.State();

    const QString bad = dir.filePath(QStringLiteral("broken.json"));
    QFile file(bad);
    REQUIRE(file.open(QIODevice::WriteOnly));
    file.write(QByteArrayLiteral("{ not json"));
    file.close();
    controller.OpenProject(bad);
    // The previous workspace is unchanged; the failure is a last result.
    CHECK(controller.State().DescriptorPath == before.DescriptorPath);
    CHECK(controller.State().Saved == before.Saved);
    CHECK(controller.State().Result.Kind == Outcome::Failed);
}

TEST_CASE("Editing produces a dirty draft; Save makes it clean and survives reload", "[editor][controller]")
{
    QTemporaryDir dir;
    const QString path = WriteDescriptor(dir, ValidDescriptor());
    EditorController controller(NoTooling());
    controller.OpenProject(path);

    ProjectDescriptor edited = controller.State().Draft;
    edited.Name = QStringLiteral("renamed");
    controller.EditDraft(edited);
    CHECK(controller.State().Dirty());

    controller.Save();
    CHECK_FALSE(controller.State().Dirty());

    controller.Reload();
    CHECK(controller.State().Saved.Name == QStringLiteral("renamed"));
}

TEST_CASE("A failed Save keeps the dirty draft", "[editor][controller]")
{
    QTemporaryDir dir;
    const QString path = WriteDescriptor(dir, ValidDescriptor());
    EditorController controller(NoTooling());
    controller.OpenProject(path);

    ProjectStore::FaultHooks hooks;
    hooks.FailCommit = []() { return true; };
    controller.Store().SetFaultHooks(hooks);

    ProjectDescriptor edited = controller.State().Draft;
    edited.Name = QStringLiteral("willfail");
    controller.EditDraft(edited);
    controller.Save();
    CHECK(controller.State().Dirty()); // draft retained
    CHECK(controller.State().Result.Kind == Outcome::Failed);
}

TEST_CASE("Preset change invalidates the discovered-target cache", "[editor][controller]")
{
    QTemporaryDir dir;
    const QString path = WriteDescriptor(dir, ValidDescriptor());
    EditorController controller(NoTooling());
    controller.OpenProject(path);
    // Simulate a prior discovery by editing then confirm a preset change clears.
    ProjectDescriptor edited = controller.State().Draft;
    edited.Preset = QStringLiteral("linux-clang-development");
    controller.EditDraft(edited);
    CHECK(controller.State().DiscoveredTargets.isEmpty());
}

TEST_CASE("Copy Job Details is bounded and omits telemetry", "[editor][controller]")
{
    QTemporaryDir dir;
    const QString path = WriteDescriptor(dir, ValidDescriptor());
    EditorController controller(NoTooling());
    controller.OpenProject(path);
    const QString details = controller.JobDetails();
    CHECK(details.contains(QStringLiteral("descriptor_digest:")));
    CHECK(details.contains(QStringLiteral("preset:")));
    CHECK(details.contains(QStringLiteral("cleanup_confirmed:")));
    // No environment dump or upload claims.
    CHECK_FALSE(details.contains(QStringLiteral("PATH=")));
    CHECK(static_cast<ludus::foundation::usize>(details.toUtf8().size()) <=
          ludus::foundation::usize{1} * 1024u * 1024u);
}

TEST_CASE("Project setup actions gate clean SDK projects and new project dialogs", "[editor][setup]")
{
    EditorController controller(NoTooling());
    MainWindow window(&controller);
    auto* create = window.findChild<QAction*>(QStringLiteral("newProjectAction"));
    auto* check = window.findChild<QAction*>(QStringLiteral("checkSetupAction"));
    auto* repair = window.findChild<QAction*>(QStringLiteral("setupProjectAction"));
    REQUIRE(create != nullptr);
    REQUIRE(check != nullptr);
    REQUIRE(repair != nullptr);
    CHECK(create->isEnabled());
    CHECK_FALSE(check->isEnabled());
    CHECK_FALSE(repair->isEnabled());
    create->trigger();
    auto* dialog = window.findChild<QDialog*>(QStringLiteral("newProjectDialog"));
    REQUIRE(dialog != nullptr);
    CHECK(dialog->isVisible());
    dialog->reject();

    WorkspaceState state;
    state.Document = DocumentState::ProjectLoaded;
    state.HasSaved = true;
    state.Saved.Version = 2;
    state.Saved.ProviderKind = Provider::Cmake;
    state.Draft = state.Saved;
    CHECK(ComputeCapabilities(state).CanProjectCheck);
    CHECK(ComputeCapabilities(state).CanProjectSetup);
    state.Draft.Name = QStringLiteral("dirty");
    CHECK_FALSE(ComputeCapabilities(state).CanProjectSetup);
    CHECK_FALSE(ComputeCapabilities(state).CanProjectCreate);
    state.OperationPhase = Phase::CleanupUnknown;
    CHECK_FALSE(ComputeCapabilities(state).CanProjectCheck);
}

TEST_CASE("A version-1 CMake project offers a cancellable update and enables Repair after confirmation",
          "[editor][setup][migration]")
{
    QTemporaryDir directory;
    const QByteArray original = ValidDescriptor();
    const QString descriptor = WriteDescriptor(directory, original);
    const QString lock = directory.filePath(QStringLiteral("ludus.lock.json"));
    WriteCMakeProject(directory.path(), true);
    EditorController controller(AvailableTooling());
    MainWindow window(&controller);
    window.show();
    controller.OpenProject(descriptor);
    QAction* updateOrNull = window.findChild<QAction*>(QStringLiteral("updateProjectAction"));
    QAction* repairOrNull = window.findChild<QAction*>(QStringLiteral("setupProjectAction"));
    QPushButton* offerOrNull = window.findChild<QPushButton*>(QStringLiteral("projectSetupNoticeRepair"));
    REQUIRE(updateOrNull != nullptr);
    REQUIRE(repairOrNull != nullptr);
    REQUIRE(offerOrNull != nullptr);
    REQUIRE(QTest::qWaitFor([&]() { return offerOrNull->isEnabled() == true && offerOrNull->isVisible() == true; },
                            ADAPTER_WAIT_MILLISECONDS) == true);
    CHECK(repairOrNull->isEnabled() == false);
    CHECK(offerOrNull->text().contains(QStringLiteral("Update")) == true);
    offerOrNull->click();
    QMessageBox* dialogOrNull = window.findChild<QMessageBox*>(QStringLiteral("projectUpdateDialog"));
    REQUIRE(dialogOrNull != nullptr);
    CHECK(dialogOrNull->informativeText().contains(QStringLiteral("ludus.project.json")) == true);
    CHECK(dialogOrNull->informativeText().contains(QStringLiteral("ludus.lock.json")) == true);
    REQUIRE(dialogOrNull->defaultButton() == dialogOrNull->button(QMessageBox::Cancel));
    dialogOrNull->defaultButton()->click();
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    QFile file(descriptor);
    REQUIRE(file.open(QIODevice::ReadOnly) == true);
    CHECK(file.readAll() == original);
    file.close();
    CHECK(QFile::exists(lock) == false);

    ProjectDescriptor draft = controller.State().Draft;
    draft.Name = QStringLiteral("Unsaved");
    controller.EditDraft(draft);
    CHECK(updateOrNull->isEnabled() == false);
    controller.UndoProjectEdit();
    REQUIRE(updateOrNull->isEnabled() == true);
    updateOrNull->trigger();
    dialogOrNull = window.findChild<QMessageBox*>(QStringLiteral("projectUpdateDialog"));
    REQUIRE(dialogOrNull != nullptr);
    dialogOrNull->button(QMessageBox::Ok)->click();
    REQUIRE(QTest::qWaitFor([&]() { return repairOrNull->isEnabled(); }, ADAPTER_WAIT_MILLISECONDS) == true);
    CHECK(controller.State().Saved.Version == 2);
    CHECK(controller.State().Dirty() == false);
    CHECK(updateOrNull->isVisible() == false);
    CHECK(QFile::exists(lock) == true);
    CHECK(QFile::exists(directory.filePath(QStringLiteral("CMakeUserPresets.json"))) == false);
}

TEST_CASE("Opening an SDK project automatically reports missing setup without running hooks", "[editor][setup]")
{
    QTemporaryDir dir;
    QFile fixture(QStringLiteral(LUDUS_EDITOR_SOURCE_DIR) + QStringLiteral("/tests/fixtures/valid_v2_cmake.json"));
    REQUIRE(fixture.open(QIODevice::ReadOnly));
    const QString descriptor = WriteDescriptor(dir, fixture.readAll());
    QFile cmake(dir.filePath(QStringLiteral("CMakeLists.txt")));
    REQUIRE(cmake.open(QIODevice::WriteOnly));
    cmake.write("cmake_minimum_required(VERSION 3.29)\n");
    cmake.close();
    QFile hook(dir.filePath(QStringLiteral("init.sh")));
    REQUIRE(hook.open(QIODevice::WriteOnly));
    hook.write("#!/bin/sh\ntouch should-never-exist\n");
    hook.close();
    const auto root = QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT);
    ToolingPaths tooling;
    tooling.PythonPath = QString::fromUtf8(LUDUS_TEST_PYTHON);
    tooling.AdapterPath = root + QStringLiteral("/scripts/python/editor_tool.py");
    tooling.ToolingRoot = root;
    EditorController controller(tooling);
    auto* tool = controller.findChild<ToolProcess*>();
    REQUIRE(tool != nullptr);
    QSignalSpy finished(tool, &ToolProcess::Finished);
    controller.OpenProject(descriptor);
    QDeadlineTimer deadline(ADAPTER_WAIT_MILLISECONDS);
    while (controller.State().Result.Kind == Outcome::None && deadline.hasExpired() == false)
    {
        QTest::qWait(10);
    }
    CHECK(controller.State().Document == DocumentState::ProjectLoaded);
    CHECK(controller.State().Result.Kind == Outcome::Failed);
    CHECK(controller.State().Result.Message.contains(QStringLiteral("setup is missing")));
    if (finished.isEmpty())
    {
        REQUIRE(finished.wait(5000));
    }
    CHECK_FALSE(QFile::exists(dir.filePath(QStringLiteral("should-never-exist"))));
    CHECK_FALSE(QFile::exists(dir.filePath(QStringLiteral("CMakeUserPresets.json"))));
    CHECK_FALSE(QFile::exists(dir.filePath(QStringLiteral(".ludus"))));
}

TEST_CASE("Project Settings changes target platforms through the shared tooling and reports in its dialog",
          "[editor][setup]")
{
    // A project generated by the real tooling, with its GitHub workflow for this host's Linux preset.
    QTemporaryDir directory;
    const QString root = QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT);
    const QString project = directory.filePath(QStringLiteral("game"));
    QProcess create;
    create.setWorkingDirectory(root + QStringLiteral("/scripts/python"));
    create.start(QString::fromUtf8(LUDUS_TEST_PYTHON),
                 {QStringLiteral("-m"),
                  QStringLiteral("ludus_tools.cli"),
                  QStringLiteral("project"),
                  QStringLiteral("create"),
                  project,
                  QStringLiteral("--name"),
                  QStringLiteral("game"),
                  QStringLiteral("--engine"),
                  QStringLiteral("0.1.0"),
                  QStringLiteral("--profile"),
                  QStringLiteral("linux-clang-development"),
                  QStringLiteral("--ci"),
                  QStringLiteral("github"),
                  QStringLiteral("--tools-ref"),
                  QString(40, QLatin1Char('a'))});
    REQUIRE(create.waitForFinished(ADAPTER_WAIT_MILLISECONDS));
    INFO(create.readAllStandardError().toStdString());
    REQUIRE(create.exitCode() == 0);
    const QString workflowPath = QDir(project).filePath(QStringLiteral(".github/workflows/ci.yml"));
    const auto read = [](const QString& path) {
        QFile file(path);
        REQUIRE(file.open(QIODevice::ReadOnly));
        return file.readAll();
    };
    const auto write = [](const QString& path, const QByteArray& bytes) {
        QFile file(path);
        REQUIRE(file.open(QIODevice::WriteOnly));
        file.write(bytes);
    };
    const QString platformsPath = QDir(project).filePath(QStringLiteral("ludus.platforms.json"));

    ToolingPaths tooling;
    tooling.PythonPath = QString::fromUtf8(LUDUS_TEST_PYTHON);
    tooling.AdapterPath = root + QStringLiteral("/scripts/python/editor_tool.py");
    tooling.ToolingRoot = root;
    EditorController controller(tooling);
    MainWindow window(&controller);
    controller.OpenProject(QDir(project).filePath(QStringLiteral("ludus.project.json")));
    REQUIRE(ReadTargetPlatformsRecord(project).Platforms == QStringList{QStringLiteral("linux-x64")});
    // Opening queues a read-only setup check; the change waits for it like every other job.
    REQUIRE(QTest::qWaitFor([&] { return controller.Caps().CanChangePlatforms; }, ADAPTER_WAIT_MILLISECONDS));
    QLabel* summary = window.findChild<QLabel*>(QStringLiteral("projectTargetPlatforms"));
    QPushButton* change = window.findChild<QPushButton*>(QStringLiteral("projectChangePlatforms"));
    REQUIRE(summary != nullptr);
    REQUIRE(change != nullptr);
    CHECK(summary->text() == QStringLiteral("Linux (x64)"));
    REQUIRE(QTest::qWaitFor([&] { return change->isEnabled(); }, ADAPTER_WAIT_MILLISECONDS));

    const auto openDialog = [&window, change]() {
        change->click();
        QDialog* dialogOrNull = window.findChild<QDialog*>(QStringLiteral("targetPlatformsDialog"));
        REQUIRE(dialogOrNull != nullptr);
        return dialogOrNull;
    };
    QDialog* dialog = openDialog();
    QCheckBox* appleSilicon = dialog->findChild<QCheckBox*>(QStringLiteral("targetPlatform-macos-arm64"));
    QCheckBox* intel = dialog->findChild<QCheckBox*>(QStringLiteral("targetPlatform-macos-x64"));
    QPushButton* apply = dialog->findChild<QPushButton*>(QStringLiteral("targetPlatformsApply"));
    QLabel* validation = dialog->findChild<QLabel*>(QStringLiteral("targetPlatformsValidation"));
    QLabel* status = dialog->findChild<QLabel*>(QStringLiteral("targetPlatformsStatus"));
    QPlainTextEdit* result = dialog->findChild<QPlainTextEdit*>(QStringLiteral("targetPlatformsResult"));
    REQUIRE(appleSilicon != nullptr);
    REQUIRE(intel != nullptr);
    REQUIRE(apply != nullptr);
    REQUIRE(validation != nullptr);
    REQUIRE(status != nullptr);
    REQUIRE(result != nullptr);

    // Hosted runners cannot build macOS (Intel): refused in the dialog before any job starts.
    intel->setChecked(true);
    CHECK_FALSE(apply->isEnabled());
    CHECK(validation->text().contains(QStringLiteral("cannot build macOS (Intel)")));
    intel->setChecked(false);
    CHECK(validation->text().isEmpty());

    // The workflow is still exactly as generated, so the tooling regenerates it; the descriptor stays as it was.
    const QByteArray descriptorBytes = read(QDir(project).filePath(QStringLiteral("ludus.project.json")));
    appleSilicon->setChecked(true);
    REQUIRE(apply->isEnabled());
    apply->click();
    REQUIRE(QTest::qWaitFor([&] { return result->isVisible(); }, ADAPTER_WAIT_MILLISECONDS));
    CHECK(status->text() == QStringLiteral("Saved the target platforms."));
    CHECK(result->toPlainText().contains(QStringLiteral("Updated .github/workflows/ci.yml")));
    CHECK(ReadTargetPlatformsRecord(project).Platforms ==
          QStringList({QStringLiteral("linux-x64"), QStringLiteral("macos-arm64")}));
    CHECK(read(QDir(project).filePath(QStringLiteral("ludus.project.json"))) == descriptorBytes);
    CHECK_FALSE(controller.State().Dirty());
    CHECK(read(workflowPath).contains("build-and-test-macos-arm64:"));
    CHECK(summary->text() == QStringLiteral("Linux (x64), macOS (Apple silicon)"));
    dialog->close();
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);

    // An edited workflow is never rewritten: the dialog shows the job to delete instead.
    QByteArray edited = read(workflowPath);
    edited.replace("branches: [main]", "branches: [main, release]");
    write(workflowPath, edited);
    REQUIRE(QTest::qWaitFor([&] { return change->isEnabled(); }, ADAPTER_WAIT_MILLISECONDS));
    dialog = openDialog();
    dialog->findChild<QCheckBox*>(QStringLiteral("targetPlatform-linux-x64"))->setChecked(false);
    apply = dialog->findChild<QPushButton*>(QStringLiteral("targetPlatformsApply"));
    result = dialog->findChild<QPlainTextEdit*>(QStringLiteral("targetPlatformsResult"));
    apply->click();
    REQUIRE(QTest::qWaitFor([&] { return result->isVisible(); }, ADAPTER_WAIT_MILLISECONDS));
    CHECK(result->toPlainText().contains(QStringLiteral("Delete the job that runs on `ubuntu-24.04`")));
    CHECK(read(workflowPath) == edited);
    CHECK(ReadTargetPlatformsRecord(project).Platforms == QStringList{QStringLiteral("macos-arm64")});
    CHECK(summary->text() == QStringLiteral("macOS (Apple silicon)"));
    dialog->close();
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);

    // An unusable record is reported in the dialog with its repair, and Apply replaces it.
    write(platformsPath, QByteArray(R"({"version": 1, "platforms": ["macos-arm64", "linux-x64"]})"));
    CHECK(ReadTargetPlatformsRecord(project).Problem.contains(QStringLiteral("in that order")));
    REQUIRE(QTest::qWaitFor([&] { return change->isEnabled(); }, ADAPTER_WAIT_MILLISECONDS));
    dialog = openDialog();
    QLabel* recordProblem = dialog->findChild<QLabel*>(QStringLiteral("targetPlatformsRecordProblem"));
    REQUIRE(recordProblem != nullptr);
    CHECK(recordProblem->isVisibleTo(dialog));
    CHECK(recordProblem->text().contains(QStringLiteral("Apply records the selection below in its place")));
    dialog->findChild<QCheckBox*>(QStringLiteral("targetPlatform-macos-arm64"))->setChecked(true);
    result = dialog->findChild<QPlainTextEdit*>(QStringLiteral("targetPlatformsResult"));
    dialog->findChild<QPushButton*>(QStringLiteral("targetPlatformsApply"))->click();
    REQUIRE(QTest::qWaitFor([&] { return result->isVisible(); }, ADAPTER_WAIT_MILLISECONDS));
    CHECK_FALSE(recordProblem->isVisibleTo(dialog));
    const TargetPlatformsRecord repaired = ReadTargetPlatformsRecord(project);
    CHECK(repaired.Problem.isEmpty());
    CHECK(repaired.Platforms.contains(QStringLiteral("macos-arm64")));
    dialog->close();
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);

    // A descriptor changed behind the Editor is refused, and the reason stays in the dialog.
    REQUIRE(QTest::qWaitFor([&] { return change->isEnabled(); }, ADAPTER_WAIT_MILLISECONDS));
    dialog = openDialog();
    const QString descriptorPath = QDir(project).filePath(QStringLiteral("ludus.project.json"));
    write(descriptorPath, read(descriptorPath) + "\n");
    dialog->findChild<QCheckBox*>(QStringLiteral("targetPlatform-linux-x64"))->setChecked(true);
    validation = dialog->findChild<QLabel*>(QStringLiteral("targetPlatformsValidation"));
    dialog->findChild<QPushButton*>(QStringLiteral("targetPlatformsApply"))->click();
    REQUIRE(QTest::qWaitFor([&] { return validation->text().contains(QStringLiteral("were not changed")); },
                            ADAPTER_WAIT_MILLISECONDS));
    CHECK(validation->isVisible());
    QCoreApplication::processEvents();
    CHECK(validation->text().contains(QStringLiteral("were not changed")));
    CHECK(read(workflowPath) == edited);
}

TEST_CASE("Editor New Project verifies the SDK project and opens it after bridge shutdown",
          "[editor][setup][integration]")
{
    const QString sdk = qEnvironmentVariable("LUDUS_SETUP_TEST_SDK");
    const QString tools = qEnvironmentVariable("LUDUS_SETUP_TEST_TOOLS");
    if (sdk.isEmpty() || tools.isEmpty())
    {
        SKIP("Requires an installed native SDK and prepared tooling checkout");
    }
    QTemporaryDir dir;
    const QString destination = dir.filePath(QStringLiteral("NewGame"));
    ToolingPaths paths;
    paths.PythonPath = QString::fromUtf8(LUDUS_TEST_PYTHON);
    paths.AdapterPath = QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT) + QStringLiteral("/scripts/python/editor_tool.py");
    paths.ToolingRoot = tools;
    EditorController controller(paths);
    ProjectCreationOptions creation;
    creation.Destination = destination;
    creation.Name = QStringLiteral("NewGame");
    creation.Sdk = sdk;
    controller.CreateProject(creation);
    QDeadlineTimer deadline(60000);
    while ((controller.State().Document != DocumentState::ProjectLoaded ||
            controller.Caps().CanCloseImmediately == false) &&
           deadline.hasExpired() == false)
    {
        QTest::qWait(10);
    }
    CHECK(controller.State().Document == DocumentState::ProjectLoaded);
    CHECK(controller.State().Saved.Name == QStringLiteral("NewGame"));
    CHECK_FALSE(controller.State().Dirty());
    CHECK(controller.State().Result.Kind == Outcome::Success);
    CHECK(controller.State().Result.Message.contains(QStringLiteral("Setup checked")));
    CHECK(QFile::exists(destination + QStringLiteral("/CMakeUserPresets.json")));
    CHECK_FALSE(QFile::exists(destination + QStringLiteral("/out/build/linux-clang-development/CMakeCache.txt")));
}

namespace
{
ToolingPaths MakeGameSessionTooling(const QTemporaryDir& directory)
{
    const QString adapter = directory.filePath(QStringLiteral("game_session_adapter.py"));
    QFile file(adapter);
    REQUIRE(file.open(QIODevice::WriteOnly));
    file.write(QByteArrayLiteral(R"py(import json, os, sys, time
from pathlib import Path
def send(kind, **fields):
    fields.update(protocol=1, type=kind)
    if kind != 'ready': fields['job'] = request['job']
    print(json.dumps(fields), flush=True)
send('ready')
request = json.loads(sys.stdin.readline())
def finish(code, outcome):
    send('result', code=code, outcome=outcome, stage='configuring',
         message='RAD unavailable' if code == 'MissingDebugger' else 'session stopped',
         cleanup_confirmed=True, exit_code=None, signal=None)
if request['operation'] in ('inspect_setup', 'project_check'):
    send('result', outcome='success', stage='configuring', code='Ok', message='fixture setup ready', cleanup_confirmed=True, exit_code=None, signal=None)
    sys.exit(0)
if request['operation'] == 'build_run':
    send('phase', stage='configuring')
    send('phase', stage='building')
    send('phase', stage='launching')
    send('runtime_started', pid=os.getpid(), executable='/fixture/headless-game', cwd=os.getcwd(), args=[])
    if request.get('wait_for_game_window'):
        deadline = time.monotonic() + 5
        window = Path(request['project']).with_name('show_window')
        while not window.exists() and time.monotonic() < deadline:
            time.sleep(.02)
        if window.exists(): send('runtime_ready')
    for line in sys.stdin:
        if json.loads(line).get('type') == 'cancel': break
    send('result', outcome='cancelled', stage='stopping', code='Cancelled',
         message='runtime stopped', cleanup_confirmed=True, exit_code=0, signal=None)
    sys.exit(0)
if not request.get('setup_debugger') and not request.get('debugger'):
    finish('MissingDebugger', 'failed')
else:
    Path(request['project']).with_name('debug_request.json').write_text(json.dumps(request))
    send('phase', stage='configuring')
    send('phase', stage='launching')
    send('debugger_started', pid=os.getpid(), debugger='/fixture/RAD', executable='/fixture/game')
    for line in sys.stdin:
        if json.loads(line).get('type') == 'cancel': break
    finish('Cancelled', 'cancelled')
)py"));
    file.close();
    ToolingPaths paths;
    paths.PythonPath = QString::fromUtf8(LUDUS_TEST_PYTHON);
    paths.AdapterPath = adapter;
    paths.ToolingRoot = directory.path();
    return paths;
}

QMessageBox* WaitForDebugPrompt(MainWindow& window)
{
    QDeadlineTimer deadline(ADAPTER_WAIT_MILLISECONDS);
    QMessageBox* dialog = nullptr;
    while (dialog == nullptr && deadline.hasExpired() == false)
    {
        QTest::qWait(10);
        dialog = window.findChild<QMessageBox*>(QStringLiteral("debuggerSetupDialog"));
    }
    return dialog;
}

void WaitForDebugSession(EditorController& controller)
{
    QDeadlineTimer deadline(ADAPTER_WAIT_MILLISECONDS);
    while (controller.State().OperationPhase != Phase::Debugging && deadline.hasExpired() == false)
    {
        QTest::qWait(10);
    }
    REQUIRE(controller.State().OperationPhase == Phase::Debugging);
}

void StopDebugSession(EditorController& controller)
{
    controller.Stop();
    QDeadlineTimer deadline(ADAPTER_WAIT_MILLISECONDS);
    while (controller.Caps().CanCloseImmediately == false && deadline.hasExpired() == false)
    {
        QTest::qWait(10);
    }
    REQUIRE(controller.State().OperationPhase == Phase::Idle);
    CHECK(controller.State().Result.Kind == Outcome::Cancelled);
}
} // namespace

TEST_CASE("A windowless run reports the process and can be stopped", "[editor][controller][launch]")
{
    QTemporaryDir directory;
    const QString project = WriteDescriptor(directory, MakePlayDescriptor());
    EditorController controller(MakeGameSessionTooling(directory),
                                nullptr,
                                directory.filePath(QStringLiteral("recent.json")));
    MainWindow window(&controller, nullptr, directory.filePath(QStringLiteral("workspace.json")));
#if defined(Q_OS_MACOS)
    QAction* launchOrNull = window.findChild<QAction*>(QStringLiteral("buildRunWithoutWindowAction"));
#else
    QAction* launchOrNull = window.findChild<QAction*>(QStringLiteral("buildLaunchAction"));
#endif
    QLabel* runtimeOrNull = window.findChild<QLabel*>(QStringLiteral("runtimeStatus"));
    QLabel* statusOrNull = window.findChild<QLabel*>(QStringLiteral("workspaceStatus"));
    REQUIRE(launchOrNull != nullptr);
    REQUIRE(runtimeOrNull != nullptr);
    REQUIRE(statusOrNull != nullptr);
    controller.OpenProject(project);
    REQUIRE(QTest::qWaitFor(
        [&] {
            return controller.State().SetupStatus.startsWith(QStringLiteral("CMake setup ready")) &&
                   launchOrNull->isEnabled() == true;
        },
        ADAPTER_WAIT_MILLISECONDS));

    launchOrNull->trigger();
    const bool isRunning =
        QTest::qWaitFor([&] { return controller.State().OperationPhase == Phase::Running; }, ADAPTER_WAIT_MILLISECONDS);
    INFO(controller.JobDetails().toStdString());
    REQUIRE(isRunning == true);
    CHECK(statusOrNull->text().startsWith(QStringLiteral("Process running")) == true);
    CHECK(runtimeOrNull->text().startsWith(QStringLiteral("The project executable is running.")) == true);
    CHECK(runtimeOrNull->text().contains(QStringLiteral("Copy Job Details")) == true);
    CHECK(runtimeOrNull->text().contains(QStringLiteral("window"), Qt::CaseInsensitive) == false);

    controller.Stop();
    REQUIRE(QTest::qWaitFor([&] { return controller.Caps().CanCloseImmediately; }, ADAPTER_WAIT_MILLISECONDS));
    CHECK(controller.State().Result.Kind == Outcome::Cancelled);
    CHECK(runtimeOrNull->text() == QStringLiteral("No runtime."));
}

#if defined(Q_OS_MACOS)
TEST_CASE("Launch waits for the game window and reports when it opens", "[editor][controller][launch]")
{
    QTemporaryDir directory;
    const QString project = WriteDescriptor(directory, MakePlayDescriptor());
    EditorController controller(MakeGameSessionTooling(directory),
                                nullptr,
                                directory.filePath(QStringLiteral("recent.json")));
    MainWindow window(&controller, nullptr, directory.filePath(QStringLiteral("workspace.json")));
    QAction* launchOrNull = window.findChild<QAction*>(QStringLiteral("buildLaunchAction"));
    QLabel* statusOrNull = window.findChild<QLabel*>(QStringLiteral("workspaceStatus"));
    REQUIRE(launchOrNull != nullptr);
    REQUIRE(statusOrNull != nullptr);
    controller.OpenProject(project);
    REQUIRE(QTest::qWaitFor(
        [&] {
            return controller.State().SetupStatus.startsWith(QStringLiteral("CMake setup ready")) &&
                   launchOrNull->isEnabled() == true;
        },
        ADAPTER_WAIT_MILLISECONDS));
    launchOrNull->trigger();
    REQUIRE(QTest::qWaitFor([&] { return statusOrNull->text().startsWith(QStringLiteral("Waiting for game window")); },
                            ADAPTER_WAIT_MILLISECONDS));
    CHECK(controller.IsRuntimeReady() == false);
    QFile showWindow(directory.filePath(QStringLiteral("show_window")));
    REQUIRE(showWindow.open(QIODevice::WriteOnly));
    showWindow.close();
    REQUIRE(QTest::qWaitFor([&] { return statusOrNull->text().startsWith(QStringLiteral("Game window opened")); },
                            ADAPTER_WAIT_MILLISECONDS));
    CHECK(controller.IsRuntimeReady() == true);
    controller.Stop();
    REQUIRE(QTest::qWaitFor([&] { return controller.Caps().CanCloseImmediately; }, ADAPTER_WAIT_MILLISECONDS));
    CHECK(controller.State().Result.Kind == Outcome::Cancelled);
}
#endif

TEST_CASE("Debug is visible and optional setup is offered only after a Debug request", "[editor][debug]")
{
#if defined(Q_OS_MACOS)
    SKIP("RAD sessions are Linux-only; macOS capability gates are tested separately");
#endif
    QTemporaryDir dir;
    EditorController controller(MakeGameSessionTooling(dir));
    MainWindow window(&controller);
    QAction* action = window.findChild<QAction*>(QStringLiteral("buildDebugAction"));
    QToolButton* buildButton = window.findChild<QToolButton*>(QStringLiteral("gameBuildButton"));
    REQUIRE(action != nullptr);
    REQUIRE(buildButton != nullptr);
    // Debug is one of the ways to build and start the game in the toolbar's Build split button.
    REQUIRE(buildButton->menu() != nullptr);
    CHECK(buildButton->menu()->actions().contains(action));
    CHECK_FALSE(action->isEnabled());
    controller.OpenProject(WriteDescriptor(dir, ValidDescriptor()));
    QTest::qWait(10);
    CHECK(window.findChild<QMessageBox*>(QStringLiteral("debuggerSetupDialog")) == nullptr);
    REQUIRE(QTest::qWaitFor([&] { return action->isEnabled(); }, ADAPTER_WAIT_MILLISECONDS));
    action->trigger();
    auto* dialog = WaitForDebugPrompt(window);
    REQUIRE(dialog != nullptr);
    CHECK(controller.Caps().CanCloseImmediately);
    CHECK(controller.State().Result.Code == ResultCode::MissingDebugger);
    REQUIRE(dialog->defaultButton() != nullptr);
    CHECK(dialog->standardButton(dialog->defaultButton()) == QMessageBox::Cancel);
    dialog->reject();
    QTest::qWait(10);
    CHECK_FALSE(QFile::exists(dir.filePath(QStringLiteral("debug_request.json"))));
    CHECK(controller.Caps().CanBuildDebug);
}

TEST_CASE("Explicit RAD setup continues the same clean project and Stop closes the session", "[editor][debug]")
{
#if defined(Q_OS_MACOS)
    SKIP("RAD sessions are Linux-only; macOS capability gates are tested separately");
#endif
    QTemporaryDir dir;
    EditorController controller(MakeGameSessionTooling(dir));
    MainWindow window(&controller);
    const QString project = WriteDescriptor(dir, ValidDescriptor());
    controller.OpenProject(project);
    const QString digest = controller.State().SavedDigest;
    controller.BuildDebug();
    auto* dialog = WaitForDebugPrompt(window);
    REQUIRE(dialog != nullptr);
    auto* setup = dialog->findChild<QPushButton*>(QStringLiteral("setupRadButton"));
    REQUIRE(setup != nullptr);
    setup->click();
    WaitForDebugSession(controller);
    CHECK_FALSE(controller.Caps().CanBuildDebug);
    auto* recentMenu = window.findChild<QMenu*>(QStringLiteral("recentProjectsMenu"));
    auto* recentOpen = window.findChild<QPushButton*>(QStringLiteral("openRecentProjectButton"));
    auto* clearRecent = window.findChild<QAction*>(QStringLiteral("clearRecentProjectsAction"));
    REQUIRE(recentMenu != nullptr);
    REQUIRE(recentOpen != nullptr);
    REQUIRE(clearRecent != nullptr);
    CHECK_FALSE(recentMenu->isEnabled());
    CHECK_FALSE(recentOpen->isEnabled());
    CHECK_FALSE(clearRecent->isEnabled());
    const auto recentCount = controller.RecentProjects().size();
    controller.ClearRecentProjects();
    CHECK(controller.RecentProjects().size() == recentCount);
    CHECK(controller.Caps().CanStop);
    CHECK(controller.State().DescriptorPath == project);
    CHECK(controller.State().SavedDigest == digest);
    CHECK(controller.State().Saved.Preset == QStringLiteral("linux-clang-debug"));
    QFile request(dir.filePath(QStringLiteral("debug_request.json")));
    REQUIRE(request.open(QIODevice::ReadOnly));
    CHECK(request.readAll().contains("\"setup_debugger\": true"));
    StopDebugSession(controller);
}

TEST_CASE("A stale debugger setup dialog cannot debug a different project", "[editor][debug]")
{
#if defined(Q_OS_MACOS)
    SKIP("RAD sessions are Linux-only; macOS capability gates are tested separately");
#endif
    QTemporaryDir dir;
    EditorController controller(MakeGameSessionTooling(dir));
    MainWindow window(&controller);
    controller.OpenProject(WriteDescriptor(dir, ValidDescriptor()));
    controller.BuildDebug();
    auto* dialog = WaitForDebugPrompt(window);
    REQUIRE(dialog != nullptr);
    auto* setup = dialog->findChild<QPushButton*>(QStringLiteral("setupRadButton"));
    REQUIRE(setup != nullptr);
    QTemporaryDir second;
    const QString project = WriteDescriptor(second, ValidDescriptor());
    controller.OpenProject(project);
    setup->click();
    QTest::qWait(30);
    CHECK(controller.State().DescriptorPath == project);
    REQUIRE(QTest::qWaitFor([&] { return controller.Caps().CanBuildDebug; }, ADAPTER_WAIT_MILLISECONDS));
    CHECK_FALSE(QFile::exists(second.filePath(QStringLiteral("debug_request.json"))));
    CHECK_FALSE(QFile::exists(dir.filePath(QStringLiteral("debug_request.json"))));
}

TEST_CASE("An existing RAD executable can open a session without installation", "[editor][debug]")
{
#if defined(Q_OS_MACOS)
    SKIP("RAD sessions are Linux-only; macOS capability gates are tested separately");
#endif
    QTemporaryDir dir;
    EditorController controller(MakeGameSessionTooling(dir));
    controller.OpenProject(WriteDescriptor(dir, ValidDescriptor()));
    controller.BuildDebug(QStringLiteral("/fixture/RAD executable"));
    WaitForDebugSession(controller);
    CHECK(controller.State().OperationPhase != Phase::Running);
    StopDebugSession(controller);
}

TEST_CASE("Play menu follows saved project and tooling eligibility", "[editor][controller][play]")
{
    QTemporaryDir dir;
    const QString path = WriteDescriptor(dir, MakePlayDescriptor());
    QFile sidecar(dir.filePath(QStringLiteral("ludus.play.json")));
    REQUIRE(sidecar.open(QIODevice::WriteOnly));
    sidecar.write(QByteArrayLiteral("{\"version\":1,\"host_target\":\"game_host\",\"module_target\":\"game_module\"}"));
    sidecar.close();

    ToolingPaths tooling;
    tooling.PythonPath = QString::fromUtf8(LUDUS_TEST_PYTHON);
    tooling.ToolingRoot = QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT);
    tooling.AdapterPath = QDir(tooling.ToolingRoot).filePath(QStringLiteral("scripts/python/editor_tool.py"));
    EditorController controller(tooling);
    MainWindow window(&controller);
    controller.OpenProject(path);
    auto* play = window.findChild<QAction*>(QStringLiteral("play.start"));
    auto* reload = window.findChild<QAction*>(QStringLiteral("play.reload"));
    REQUIRE(play != nullptr);
    REQUIRE(reload != nullptr);
#if defined(Q_OS_MACOS)
    CHECK_FALSE(play->isEnabled());
#else
    REQUIRE(QTest::qWaitFor([&] { return play->isEnabled(); }, ADAPTER_WAIT_MILLISECONDS));
#endif
    CHECK_FALSE(reload->isEnabled());

    auto edited = controller.State().Draft;
    edited.Name = QStringLiteral("dirty");
    controller.EditDraft(edited);
    CHECK_FALSE(play->isEnabled());
}

TEST_CASE("Live Play ownership prevents a competing RAD debug job", "[editor][debug][play]")
{
#if !defined(Q_OS_LINUX)
    SKIP("Competing RAD ownership is exercised on the Linux profile that supports it.");
#endif
    QTemporaryDir dir;
    const ToolingPaths tooling = MakeGameSessionTooling(dir);
    REQUIRE(QDir(dir.path()).mkpath(QStringLiteral("scripts/python")));
    QFile playTool(dir.filePath(QStringLiteral("scripts/python/play_tool.py")));
    REQUIRE(playTool.open(QIODevice::WriteOnly));
    playTool.close();
    QFile sidecar(dir.filePath(QStringLiteral("ludus.play.json")));
    REQUIRE(sidecar.open(QIODevice::WriteOnly));
    sidecar.write("{}");
    sidecar.close();
    EditorController controller(tooling);
    MainWindow window(&controller);
    controller.OpenProject(WriteDescriptor(dir, MakePlayDescriptor()));
    REQUIRE(QTest::qWaitFor([&] { return controller.CanPlay(); }, ADAPTER_WAIT_MILLISECONDS));
    controller.Play();
    REQUIRE(controller.PlayState().Phase == PlayPhase::Starting);
    CHECK_FALSE(controller.Caps().CanBuildDebug);
    auto* debug = window.findChild<QAction*>(QStringLiteral("buildDebugAction"));
    REQUIRE(debug != nullptr);
    CHECK_FALSE(debug->isEnabled());
    const auto job = controller.State().ActiveJob;
    controller.BuildDebug(QStringLiteral("/fixture/RAD executable"));
    CHECK(controller.State().ActiveJob == job);
    REQUIRE(QTest::qWaitFor([&] { return controller.Caps().CanCloseImmediately; }, ADAPTER_WAIT_MILLISECONDS));
    CHECK(controller.PlayState().Phase == PlayPhase::Stopped);
    CHECK_FALSE(QFile::exists(dir.filePath(QStringLiteral("debug_request.json"))));
}

#if defined(Q_OS_MACOS)
TEST_CASE("macOS keeps native build/run while gating deferred debugger and missing play tools", "[editor][macos]")
{
    QTemporaryDir dir;
    const QByteArray descriptor = QByteArrayLiteral(R"json({"version":2,"name":"Mac Game","provider":"cmake",
"source_dir":".","preset":"macos-clang-development","target":"game","run":{"cwd":".","args":[]},
"engine":{"version":"0.1.0","components":["FoundationBase"],"features":[]}})json");
    EditorController controller(NoTooling());
    MainWindow window(&controller);
    controller.OpenProject(WriteDescriptor(dir, descriptor));
    CHECK(controller.State().Saved.Preset == QStringLiteral("macos-clang-development"));
    CHECK(controller.Caps().CanBuildRun);
    CHECK_FALSE(controller.Caps().CanBuildDebug);
    CHECK(controller.Caps().CanReleaseInit);
    CHECK(controller.Caps().CanPackage);
    CHECK_FALSE(controller.CanPlay());
    const auto job = controller.State().ActiveJob;
    controller.BuildDebug();
    controller.Play();
    CHECK(controller.State().ActiveJob == job);
}
#endif

TEST_CASE("Rendering tool failures invalidate setup readiness without running tools or changing the project",
          "[editor][setup][shader-setup]")
{
    QTemporaryDir directory;
    const QByteArray descriptor = ValidDescriptor();
    const QString path = WriteDescriptor(directory, descriptor);
    EditorController controller(NoTooling());
    MainWindow window(&controller);
    controller.OpenProject(path);
    const QString problem = QStringLiteral("Rendering tools need preparation. Choose Repair setup.");
    controller.ReportProjectSetupProblem(problem);
    CHECK(controller.State().SetupProblem == problem);
    CHECK(controller.State().SetupStatus.contains(problem) == true);
    CHECK(controller.Caps().CanCloseImmediately == true);
    CHECK(controller.State().Dirty() == false);
    QFile saved(path);
    REQUIRE(saved.open(QIODevice::ReadOnly) == true);
    CHECK(saved.readAll() == descriptor);
    controller.ReportProjectSetupProblem({});
    CHECK(controller.State().SetupProblem == problem);
    REQUIRE(controller.CloseProject() == true);
    controller.ReportProjectSetupProblem(problem);
    CHECK(controller.State().SetupProblem.isEmpty() == true);
}
