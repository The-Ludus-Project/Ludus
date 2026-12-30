// Explicit S5 journey uses a real Qt workspace, installed SDK, compiler and
// out-of-process GameHost. Offscreen rendering proves wiring, not GPU output.
#include "internal/code_document_tab.h"
#include "internal/code_editor.h"
#include "internal/code_editor_area.h"
#include "internal/controller.h"
#include "internal/document_well.h"
#include "internal/main_window.h"
#include "internal/native_debug_workspace.h"
#include "internal/play_capture.h"
#include "internal/play_process.h"
#include "internal/script_workspace.h"
#include "internal/state_view.h"

#include "design_tokens.h"

#include <ludus/foundation/base/types.h>

#include <catch2/catch_test_macros.hpp>

#include <QAbstractButton>
#include <QAction>
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QCryptographicHash>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QDirIterator>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSaveFile>
#include <QScrollArea>
#include <QScrollBar>
#include <QSpinBox>
#include <QSplitter>
#include <QTabBar>
#include <QTableWidget>
#include <QTemporaryDir>
#include <QTest>
#include <QTextBlock>
#include <QTextBrowser>
#include <QTextCursor>
#include <QTextDocument>
#include <QTimer>
#include <QToolButton>
#include <QTreeWidget>

using namespace ludus::editor;
namespace
{
template <typename Predicate>
bool Await(Predicate&& predicate)
{
    QElapsedTimer timer;
    timer.start();
    while (predicate() == false && timer.elapsed() < 90000)
    {
        QTest::qWait(20);
    }
    return predicate();
}
// The workspace also inspects by itself once Play runs, so a status alone does not mean this request finished.
// Requests sent while another is outstanding are dropped.
void InspectScripts(ScriptWorkspace& inoutWorkspace, const EditorController& controller)
{
    REQUIRE(Await([&]() { return controller.PlayState().ScriptBusy == false; }) == true);
    inoutWorkspace.Send(QStringLiteral("inspect"));
    REQUIRE(Await([&]() {
                return controller.PlayState().ScriptBusy == false &&
                       controller.PlayState().ScriptStatus.isEmpty() == false;
            }) == true);
}
struct PlayCleanup
{
    EditorController& Controller;
    QString Directory;
    ~PlayCleanup()
    {
        Controller.Stop();
        if (Await([&]() { return Controller.PlayState().Phase == PlayPhase::Stopped; }))
        {
            // Generation directories are intentionally sealed while leased.
            // Restore only this test-owned tree's directory permissions after Stop.
            QDirIterator directories(Directory,
                                     QDir::Dirs | QDir::Hidden | QDir::NoDotAndDotDot | QDir::NoSymLinks,
                                     QDirIterator::Subdirectories);
            while (directories.hasNext())
            {
                (void)QFile::setPermissions(directories.next(), QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
            }
        }
    }
};
void WriteScript(const QString& path, const QByteArray& bytes)
{
    QSaveFile file(path);
    REQUIRE(file.open(QIODevice::WriteOnly));
    REQUIRE(file.write(bytes) == bytes.size());
    REQUIRE(file.commit());
}
QByteArray ReadScript(const QString& path)
{
    QFile file(path);
    REQUIRE(file.open(QIODevice::ReadOnly));
    return file.readAll();
}
QPushButton* Button(const QWidget& workspace, const QString& text)
{
    for (auto* button : workspace.findChildren<QPushButton*>())
    {
        if (button->text() == text)
        {
            return button;
        }
    }
    return nullptr;
}
/// Copies the installed-SDK scripted-game sample into `project` and runs it headless.
void CopyScriptedGame(const QString& root, const QTemporaryDir& project)
{
    REQUIRE(QDir(project.path()).mkdir(QStringLiteral("src")));
    REQUIRE(QDir(project.path()).mkdir(QStringLiteral("behaviors")));
    REQUIRE(QDir(project.path()).mkdir(QStringLiteral("assets")));
    const QDir sample(QDir(root).filePath(QStringLiteral("examples/scripted-game")));
    for (const auto& name : {QStringLiteral("CMakeLists.txt"),
                             QStringLiteral("assets/catalog.json"),
                             QStringLiteral("CMakePresets.json"),
                             QStringLiteral("ludus.project.json"),
                             QStringLiteral("ludus.lock.json"),
                             QStringLiteral("ludus.play.json"),
                             QStringLiteral("ludus.scripts.json"),
                             QStringLiteral("src/game.cpp"),
                             QStringLiteral("src/checkpoint_layout.h"),
                             QStringLiteral("src/door_input.h"),
                             QStringLiteral("src/play_trace.h"),
                             QStringLiteral("behaviors/contract.json"),
                             QStringLiteral("behaviors/package.json"),
                             QStringLiteral("behaviors/encounter.json"),
                             QStringLiteral("behaviors/encounter.luau"),
                             QStringLiteral("behaviors/finish.luau")})
    {
        REQUIRE(QFile::copy(sample.filePath(name), project.filePath(name)));
    }
}
void RunHeadless(const QString& descriptor)
{
    auto settings = QJsonDocument::fromJson(ReadScript(descriptor)).object();
    settings.insert(QStringLiteral("run"),
                    QJsonObject{{QStringLiteral("cwd"), QStringLiteral(".")},
                                {QStringLiteral("args"), QJsonArray{QStringLiteral("--headless")}}});
    WriteScript(descriptor, QJsonDocument(settings).toJson());
}
} // namespace
TEST_CASE("script assets retain drafts and reject external overwrite", "[editor][scripts]")
{
    QTemporaryDir project;
    REQUIRE(project.isValid());
    REQUIRE(QDir(project.path()).mkdir(QStringLiteral("behaviors")));
    const auto root = QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT);
    const QDir sample(QDir(root).filePath(QStringLiteral("examples/scripted-game")));
    for (const auto& name : {QStringLiteral("ludus.scripts.json"),
                             QStringLiteral("behaviors/package.json"),
                             QStringLiteral("behaviors/contract.json"),
                             QStringLiteral("behaviors/encounter.json"),
                             QStringLiteral("behaviors/encounter.luau"),
                             QStringLiteral("behaviors/finish.luau")})
    {
        REQUIRE(QFile::copy(sample.filePath(name), project.filePath(name)));
    }
    EditorController controller({});
    ScriptWorkspace workspace(&controller);
    workspace.SetProject(project.path(), project.path(), QStringLiteral("linux-clang-development"));
    auto* nodes = workspace.findChild<QTableWidget*>(QStringLiteral("scriptNodes"));
    REQUIRE(nodes != nullptr);
    ludus::foundation::int32 row = -1;
    for (ludus::foundation::int32 i = 0; i < nodes->rowCount(); ++i)
    {
        if (nodes->item(i, 1)->text() == QStringLiteral("Increment"))
        {
            row = i;
            break;
        }
    }
    REQUIRE(row >= 0);
    nodes->item(row, 2)->setText(QStringLiteral("2"));
    REQUIRE(workspace.Dirty());
    Button(workspace, QStringLiteral("Undo"))->click();
    REQUIRE_FALSE(workspace.Dirty());
    Button(workspace, QStringLiteral("Redo"))->click();
    REQUIRE(workspace.Dirty());
    REQUIRE(workspace.Save());
    nodes->item(row, 2)->setText(QStringLiteral("3"));
    REQUIRE(workspace.Dirty());
    workspace.SetProject(project.path(), project.path(), QStringLiteral("linux-clang-debug"));
    REQUIRE(workspace.Dirty());
    REQUIRE(nodes->item(row, 2)->text() == QStringLiteral("3"));
    const auto file = project.filePath(QStringLiteral("behaviors/encounter.json"));
    const auto external = ReadScript(file) + '\n';
    WriteScript(file, external);
    REQUIRE_FALSE(workspace.Save());
    REQUIRE(workspace.Dirty());
    REQUIRE(ReadScript(file) == external);
    auto* assets = workspace.findChild<QComboBox*>(QStringLiteral("scriptAssets"));
    REQUIRE(assets != nullptr);
    QTimer::singleShot(0, []() {
        auto* dialog = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
        REQUIRE(dialog != nullptr);
        dialog->button(QMessageBox::Cancel)->click();
    });
    assets->setCurrentIndex(1);
    REQUIRE(assets->currentIndex() == 0);
    REQUIRE(workspace.Dirty());
    QTimer::singleShot(0, []() {
        auto* dialog = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
        REQUIRE(dialog != nullptr);
        dialog->button(QMessageBox::Discard)->click();
    });
    assets->setCurrentIndex(1);
    REQUIRE_FALSE(workspace.Dirty());
    auto* text = workspace.findChild<QPlainTextEdit*>(QStringLiteral("scriptText"));
    REQUIRE(text != nullptr);
    text->appendPlainText(QStringLiteral("-- draft"));
    REQUIRE(workspace.Dirty());
    Button(workspace, QStringLiteral("Undo"))->click();
    REQUIRE_FALSE(workspace.Dirty());
    Button(workspace, QStringLiteral("Redo"))->click();
    REQUIRE(workspace.Dirty());
}
namespace
{
/// Every control that needs a script, by its caption.
QStringList GetScriptControlCaptions()
{
    return QStringList{QStringLiteral("Save asset"),
                       QStringLiteral("Reload asset"),
                       QStringLiteral("Undo"),
                       QStringLiteral("Redo"),
                       QStringLiteral("Cook scripts"),
                       QStringLiteral("Build / Reload"),
                       QStringLiteral("Binding example"),
                       QStringLiteral("Inspect"),
                       QStringLiteral("Interact"),
                       QStringLiteral("Set breakpoint"),
                       QStringLiteral("Clear breakpoint"),
                       QStringLiteral("Continue"),
                       QStringLiteral("Into"),
                       QStringLiteral("Over"),
                       QStringLiteral("Out"),
                       QStringLiteral("Restart behavior")};
}
} // namespace
TEST_CASE("scripts tab with no script says so and greys the controls that need one", "[editor][scripts]")
{
    EditorController controller({});
    ScriptWorkspace workspace(&controller);
    workspace.resize(1000, 640);
    workspace.show();
    QApplication::processEvents();

    QWidget* emptyPage = workspace.findChild<QWidget*>(QStringLiteral("scriptEmptyPage"));
    StateView* emptyState = workspace.findChild<StateView*>(QStringLiteral("scriptEmptyState"));
    REQUIRE(emptyPage != nullptr);
    REQUIRE(emptyState != nullptr);
    CHECK(emptyPage->isVisibleTo(&workspace) == true);
    CHECK(emptyState->GetContent().Message == QStringLiteral("No script selected"));
    CHECK(emptyState->GetContent().Cause.isEmpty() == false);
    // The blank editor with its lone line number and the empty node table give way to the state.
    CHECK(workspace.findChild<QWidget*>(QStringLiteral("scriptText"))->isVisibleTo(&workspace) == false);
    CHECK(workspace.findChild<QWidget*>(QStringLiteral("scriptNodes"))->isVisibleTo(&workspace) == false);
    // An empty dropdown says why instead of staying blank, and has nothing to offer.
    QComboBox* assets = workspace.findChild<QComboBox*>(QStringLiteral("scriptAssets"));
    REQUIRE(assets != nullptr);
    CHECK(assets->isEnabled() == false);
    CHECK(assets->placeholderText().isEmpty() == false);

    for (const QString& caption : GetScriptControlCaptions())
    {
        QPushButton* button = Button(workspace, caption);
        INFO(caption.toStdString());
        REQUIRE(button != nullptr);
        CHECK(button->isEnabled() == false);
        CHECK(button->toolTip().contains(QStringLiteral("Choose a script")) == true);
    }
    CHECK(workspace.findChild<QSpinBox*>()->isEnabled() == false);
    CHECK(workspace.findChild<QWidget*>(QStringLiteral("scriptDebug"))->isEnabled() == false);
    CHECK(workspace.findChild<QWidget*>(QStringLiteral("scriptToolsPane"))->isHidden() == true);
    CHECK(Button(workspace, QStringLiteral("Save asset"))->isHidden() == true);
}
TEST_CASE("scripts tab hands the controls back once a script is chosen", "[editor][scripts]")
{
    QTemporaryDir project;
    REQUIRE(project.isValid());
    REQUIRE(QDir(project.path()).mkdir(QStringLiteral("behaviors")));
    const auto root = QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT);
    const QDir sample(QDir(root).filePath(QStringLiteral("examples/scripted-game")));
    for (const auto& name : {QStringLiteral("ludus.scripts.json"),
                             QStringLiteral("behaviors/package.json"),
                             QStringLiteral("behaviors/contract.json"),
                             QStringLiteral("behaviors/encounter.json"),
                             QStringLiteral("behaviors/encounter.luau"),
                             QStringLiteral("behaviors/finish.luau")})
    {
        REQUIRE(QFile::copy(sample.filePath(name), project.filePath(name)));
    }
    EditorController controller({});
    ScriptWorkspace workspace(&controller);
    workspace.resize(1000, 640);
    workspace.show();
    workspace.SetProject(project.path(), project.path(), QStringLiteral("linux-clang-development"));
    QApplication::processEvents();

    CHECK(workspace.findChild<QWidget*>(QStringLiteral("scriptEmptyPage"))->isVisibleTo(&workspace) == false);
    QComboBox* assets = workspace.findChild<QComboBox*>(QStringLiteral("scriptAssets"));
    REQUIRE(assets != nullptr);
    CHECK(assets->isEnabled() == true);
    CHECK(assets->placeholderText().isEmpty() == true);
    CHECK(assets->currentIndex() == 0);
    for (const QString& caption : {QStringLiteral("Save asset"), QStringLiteral("Reload asset")})
    {
        QPushButton* button = Button(workspace, caption);
        REQUIRE(button != nullptr);
        CHECK(button->isEnabled() == true);
        CHECK(button->toolTip().isEmpty() == true);
    }
    // The debugger controls still follow the play state, which is stopped here.
    QPushButton* inspect = Button(workspace, QStringLiteral("Inspect"));
    REQUIRE(inspect != nullptr);
    CHECK(inspect->isEnabled() == false);
    CHECK(inspect->toolTip().isEmpty() == true);
    QTabBar* tabs = workspace.findChild<QTabBar*>(QStringLiteral("scriptToolsTabs"));
    QToolButton* toggle = workspace.findChild<QToolButton*>(QStringLiteral("scriptToolsToggle"));
    REQUIRE(tabs != nullptr);
    REQUIRE(toggle != nullptr);
    REQUIRE(tabs->isVisible() == true);
    CHECK(inspect->isVisible() == false);
    const QString capture = qEnvironmentVariable("LUDUS_EDITOR_LAYOUT_CAPTURE");
    if (capture.isEmpty() == false)
    {
        CHECK(workspace.grab().save(capture + QStringLiteral("-scripts.png")) == true);
    }
    toggle->click();
    workspace.Refresh();
    CHECK(inspect->isVisible() == true);
    toggle->click();
    workspace.Refresh();
    CHECK(inspect->isVisible() == false);
}
TEST_CASE("script document actions save pending graph cells and route history", "[editor][scripts]")
{
    QTemporaryDir project;
    REQUIRE(project.isValid());
    REQUIRE(QDir(project.path()).mkdir(QStringLiteral("behaviors")));
    const QDir sample(
        QDir(QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT)).filePath(QStringLiteral("examples/scripted-game")));
    for (const auto& name : {QStringLiteral("ludus.scripts.json"),
                             QStringLiteral("behaviors/package.json"),
                             QStringLiteral("behaviors/contract.json"),
                             QStringLiteral("behaviors/encounter.json"),
                             QStringLiteral("behaviors/encounter.luau"),
                             QStringLiteral("behaviors/finish.luau")})
    {
        REQUIRE(QFile::copy(sample.filePath(name), project.filePath(name)));
    }
    ProjectDescriptor descriptor;
    descriptor.Name = QStringLiteral("scripts");
    descriptor.ProviderKind = Provider::Cmake;
    descriptor.SourceDir = QStringLiteral(".");
    descriptor.Preset = QStringLiteral("linux-clang-development");
    descriptor.Target = QStringLiteral("game");
    descriptor.RunCwd = QStringLiteral(".");
    const auto path = project.filePath(QStringLiteral("ludus.project.json"));
    WriteScript(path, SerializeDescriptor(descriptor));
    EditorController controller({});
    MainWindow window(&controller, nullptr, project.filePath(QStringLiteral("layout.ini")));
    controller.OpenProject(path);
    window.show();
    window.activateWindow();
    REQUIRE(Await([&]() { return controller.Caps().CanEdit; }));
    auto* workspace = window.findChild<ScriptWorkspace*>();
    REQUIRE(workspace != nullptr);
    REQUIRE(window.GetDocumentWell().OpenDocument(workspace) == true);
    auto* nodes = workspace->findChild<QTableWidget*>(QStringLiteral("scriptNodes"));
    REQUIRE(nodes != nullptr);
    ludus::foundation::int32 row = -1;
    for (ludus::foundation::int32 i = 0; i < nodes->rowCount(); ++i)
    {
        if (nodes->item(i, 1)->text() == QStringLiteral("Increment"))
        {
            row = i;
            break;
        }
    }
    REQUIRE(row >= 0);
    nodes->setCurrentCell(row, 2);
    nodes->setFocus();
    nodes->editItem(nodes->item(row, 2));
    QTest::qWait(20);
    auto* edit = qobject_cast<QLineEdit*>(QApplication::focusWidget());
    REQUIRE(edit != nullptr);
    edit->selectAll();
    QTest::keyClicks(edit, QStringLiteral("4"));
    auto* save = window.findChild<QAction*>(QStringLiteral("document.save"));
    REQUIRE(save != nullptr);
    REQUIRE(save->isEnabled());
    save->trigger();
    REQUIRE_FALSE(workspace->Dirty());
    REQUIRE(nodes->item(row, 2)->text() == QStringLiteral("4"));
    nodes->setFocus();
    QTest::qWait(20);
    auto* undo = window.findChild<QAction*>(QStringLiteral("document.undo"));
    auto* redo = window.findChild<QAction*>(QStringLiteral("document.redo"));
    REQUIRE(undo != nullptr);
    REQUIRE(redo != nullptr);
    REQUIRE(undo->isEnabled());
    undo->trigger();
    REQUIRE(workspace->Dirty());
    REQUIRE(nodes->item(row, 2)->text() == QStringLiteral("event"));
    REQUIRE(redo->isEnabled());
    redo->trigger();
    REQUIRE_FALSE(workspace->Dirty());
    REQUIRE(nodes->item(row, 2)->text() == QStringLiteral("4"));
}
TEST_CASE("editor cooks debugs and reloads installed SDK behavior generations", "[.script-journey]")
{
    REQUIRE(qEnvironmentVariable("LUDUS_SDK_PREFIX").isEmpty() == false);
    QTemporaryDir project;
    REQUIRE(project.isValid());
    const auto root = QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT);
    CopyScriptedGame(root, project);
    const QString nativeJourney = qEnvironmentVariable("LUDUS_TEST_NATIVE_DEBUG_JOURNEY");
    if (nativeJourney == QStringLiteral("unoptimized"))
    {
        const QString definition = project.filePath(QStringLiteral("CMakeLists.txt"));
        const QByteArray options = QByteArrayLiteral("\ntarget_compile_options(scripted_game_module PRIVATE -O0 -g)\n");
        WriteScript(definition, ReadScript(definition) + options);
    }
    const auto descriptor = project.filePath(QStringLiteral("ludus.project.json"));
    RunHeadless(descriptor);
    EditorController controller({QString::fromUtf8(LUDUS_TEST_PYTHON),
                                 QDir(root).filePath(QStringLiteral("scripts/python/editor_tool.py")),
                                 root});
    PlayCleanup cleanup{controller, project.path()};
    ScriptWorkspace workspace(&controller);
    workspace.resize(1100, 850);
    workspace.show();
    controller.OpenProject(descriptor);
    REQUIRE(Await([&]() { return controller.State().Busy() == false && controller.Caps().CanProjectSetup; }));
    REQUIRE_FALSE(QFile::exists(project.filePath(QStringLiteral("CMakeUserPresets.json"))));
    controller.SetupProject(qEnvironmentVariable("LUDUS_SDK_PREFIX"), {}, false);
    REQUIRE(Await([&]() { return controller.State().Busy() == false && controller.Caps().CanProjectSetup; }));
    INFO(controller.JobDetails().toStdString());
    INFO(controller.Log().Text().toStdString());
    REQUIRE(controller.State().Result.Kind == Outcome::Success);
    workspace.SetProject(project.path(), project.path(), QStringLiteral("linux-clang-development"));
    controller.CookScripts();
    REQUIRE(Await([&]() { return controller.State().Busy() == false && controller.CanPlay(); }));
    INFO(controller.State().Result.Message.toStdString());
    INFO(controller.Log().Text().toStdString());
    REQUIRE(controller.State().Result.Kind == Outcome::Success);
    controller.Play();
    const bool running = Await([&]() {
        return controller.PlayState().Phase == PlayPhase::Running ||
               (controller.PlayState().Phase == PlayPhase::Stopped &&
                controller.State().Result.Kind == Outcome::Failed && controller.State().Busy() == false);
    });
    INFO(controller.JobDetails().toStdString());
    INFO(controller.Log().Text().toStdString());
    REQUIRE(running);
    REQUIRE(controller.PlayState().Phase == PlayPhase::Running);
    InspectScripts(workspace, controller);
    auto* nodes = workspace.findChild<QTableWidget*>(QStringLiteral("scriptNodes"));
    REQUIRE(nodes != nullptr);
    ludus::foundation::int32 row = -1;
    for (ludus::foundation::int32 i = 0; i < nodes->rowCount(); ++i)
    {
        if (nodes->item(i, 1)->text() == QStringLiteral("Increment"))
        {
            row = i;
            break;
        }
    }
    REQUIRE(row >= 0);
    nodes->setCurrentCell(row, 2);
    REQUIRE(Button(workspace, QStringLiteral("Set breakpoint"))->isEnabled());
    Button(workspace, QStringLiteral("Set breakpoint"))->click();
    REQUIRE(Await([&]() { return controller.PlayState().ScriptBusy == false; }));
    QCheckBox* announcements = workspace.findChild<QCheckBox*>(QStringLiteral("debugAnnouncements"));
    REQUIRE(announcements != nullptr);
    const bool isCheckingSpeech = qEnvironmentVariableIsSet("LUDUS_TEST_DEBUG_ANNOUNCEMENTS");
    if (isCheckingSpeech == true)
    {
        announcements->setChecked(false);
    }
    workspace.Send(QStringLiteral("interact"));
    REQUIRE(Await([&]() { return controller.PlayState().ScriptPaused; }));
    REQUIRE(controller.PlayState().ScriptStatus.value(QStringLiteral("interactions")).toInt() == 0);
    REQUIRE(controller.PlayState().ScriptStatus.value(QStringLiteral("applied")).toInt() == 0);
    REQUIRE_FALSE(controller.CanBuildReload());
    const auto oldStop = controller.PlayState().ScriptStatus.value(QStringLiteral("stop"));

    const auto getStatus = [&controller]() { return controller.PlayState().ScriptStatus; };
    const auto getTopFrame = [&getStatus]() {
        return getStatus().value(QStringLiteral("frames")).toArray().at(0).toObject();
    };
    QPushButton* stepNode = Button(workspace, QStringLiteral("Step Over Node"));
    REQUIRE(stepNode != nullptr);
    const auto advanceToNode = [&](const QString& node) {
        REQUIRE(stepNode->isEnabled() == true);
        stepNode->click();
        REQUIRE(Await([&]() {
                    return stepNode->isEnabled() == true && getTopFrame().value(QStringLiteral("node")) == node;
                }) == true);
    };
    const QString conditionNode = QStringLiteral("0000000000000030");
    const QString doorNode = QStringLiteral("0000000000000040");
    const QString nextNode = QStringLiteral("0000000000000050");
    advanceToNode(conditionNode);
    advanceToNode(nextNode);
    CHECK(getStatus().value(QStringLiteral("applied")).toInt() == 0);
    CHECK(getStatus().value(QStringLiteral("staged_commands")).toInt(-1) == 0);
    CHECK(getStatus().value(QStringLiteral("door_open")).toBool() == false);
    nodes->setCurrentCell(row, 2);
    Button(workspace, QStringLiteral("Clear breakpoint"))->click();
    REQUIRE(Await([&]() { return controller.PlayState().ScriptBusy == false; }));
    REQUIRE(stepNode->isEnabled() == true);
    stepNode->click();
    REQUIRE(Await([&]() { return controller.PlayState().ScriptPaused == false; }));
    REQUIRE(getStatus().value(QStringLiteral("interactions")).toInt() == 1);

    nodes->setCurrentCell(row, 2);
    Button(workspace, QStringLiteral("Set breakpoint"))->click();
    REQUIRE(Await([&]() { return controller.PlayState().ScriptBusy == false; }));
    workspace.Send(QStringLiteral("interact"));
    REQUIRE(Await([&]() { return controller.PlayState().ScriptPaused; }));
    advanceToNode(conditionNode);
    advanceToNode(doorNode);
    const QJsonValue firstDoorLine = getTopFrame().value(QStringLiteral("line"));
    CHECK(getStatus().value(QStringLiteral("staged_commands")).toInt(-1) == 0);
    workspace.Send(QStringLiteral("over"));
    REQUIRE(Await([&]() {
                return stepNode->isEnabled() == true && getTopFrame().value(QStringLiteral("line")) != firstDoorLine;
            }) == true);
    CHECK(getTopFrame().value(QStringLiteral("node")) == doorNode);
    CHECK(getStatus().value(QStringLiteral("applied")).toInt() == 0);
    CHECK(getStatus().value(QStringLiteral("staged_commands")).toInt(-1) == 1);
    CHECK(getStatus().value(QStringLiteral("door_open")).toBool() == false);
    advanceToNode(nextNode);
    CHECK(getStatus().value(QStringLiteral("applied")).toInt() == 0);
    CHECK(getStatus().value(QStringLiteral("interactions")).toInt() == 1);
    workspace.Send(QStringLiteral("over"));
    REQUIRE(Await([&]() {
                return stepNode->isEnabled() == true &&
                       getTopFrame().value(QStringLiteral("node")).toString().isEmpty();
            }) == true);
    const QJsonValue unmappedStop = getStatus().value(QStringLiteral("stop"));
    Button(workspace, QStringLiteral("Show Generated Luau"))->click();
    CodeEditor* generated = workspace.findChild<CodeEditor*>(QStringLiteral("scriptGeneratedSource"));
    REQUIRE(generated != nullptr);
    CHECK(generated->isReadOnly() == true);
    CHECK(generated->GetDebugLine() == getTopFrame().value(QStringLiteral("line")).toInt());
    QTreeWidget* stack = workspace.findChild<QTreeWidget*>(QStringLiteral("debugStack"));
    REQUIRE(stack != nullptr);
    REQUIRE(stack->topLevelItem(0) != nullptr);
    CHECK(stack->topLevelItem(0)->text(1).contains(
        QStringLiteral(":%1").arg(getTopFrame().value(QStringLiteral("line")).toInt())));
    stepNode->click();
    CHECK(getStatus().value(QStringLiteral("stop")) == unmappedStop);
    QLabel* valueStatus = workspace.findChild<QLabel*>(QStringLiteral("debugValueStatus"));
    REQUIRE(valueStatus != nullptr);
    CHECK(valueStatus->text().contains(QStringLiteral("no matching authored node")));
    REQUIRE(workspace.grab().save(project.filePath(QStringLiteral("s5-workspace.png"))));
    workspace.Send(QStringLiteral("continue"));
    REQUIRE(Await([&]() { return controller.PlayState().ScriptPaused == false; }));
    CHECK(getStatus().value(QStringLiteral("applied")).toInt() == 1);
    CHECK(getStatus().value(QStringLiteral("interactions")).toInt() == 2);
    CHECK(getStatus().value(QStringLiteral("door_open")).toBool() == true);
    CHECK(generated->GetDebugLine() == 0);
    generated->window()->close();
    const auto beforeRestart = controller.PlayState().ScriptStatus.value(QStringLiteral("execution"));
    workspace.Send(QStringLiteral("restart"));
    REQUIRE(Await(
        [&]() { return controller.PlayState().ScriptStatus.value(QStringLiteral("execution")) != beforeRestart; }));
    REQUIRE(controller.PlayState().ScriptStatus.value(QStringLiteral("interactions")).toInt() == 0);
    workspace.Send(QStringLiteral("interact"));
    REQUIRE(Await(
        [&]() { return controller.PlayState().ScriptStatus.value(QStringLiteral("interactions")).toInt() == 1; }));
    const auto generation = controller.PlayState().Generation;
    const auto execution = controller.PlayState().ScriptStatus.value(QStringLiteral("execution"));
    nodes->item(row, 2)->setText(QStringLiteral("2"));
    REQUIRE(workspace.Dirty());
    REQUIRE(workspace.Save());
    REQUIRE_FALSE(Button(workspace, QStringLiteral("Set breakpoint"))->isEnabled());
    controller.CookScripts();
    REQUIRE(Await([&]() { return controller.State().Busy() == false && controller.CanBuildReload(); }));
    REQUIRE(controller.State().Result.Kind == Outcome::Success);
    REQUIRE_FALSE(Button(workspace, QStringLiteral("Set breakpoint"))->isEnabled());
    const auto textPath = project.filePath(QStringLiteral("behaviors/encounter.luau"));
    const auto text = ReadScript(textPath);
    WriteScript(textPath, QByteArray("--!strict\nreturn broken syntax\n"));
    controller.CookScripts();
    // The cook's result arrives before its tool process exits, and BuildReload ignores a request until it has:
    // wait for CanBuildReload, as after the first cook, or the reload below is never queued.
    REQUIRE(Await([&]() { return controller.State().Busy() == false && controller.CanBuildReload(); }) == true);
    REQUIRE(controller.State().Result.Kind == Outcome::Failed);
    const QList<ErrorListEntry> errors = workspace.GetCookEntries();
    REQUIRE(errors.isEmpty() == false);
    CHECK(errors.constFirst().File == QStringLiteral("encounter.luau"));
    CHECK(errors.constFirst().Location.startsWith(QStringLiteral("2:")) == true);
    REQUIRE(workspace.ActivateCookDiagnostic(errors.constFirst().SourceIndex) == true);
    controller.BuildReload();
    REQUIRE(Await([&]() { return controller.State().Busy() == false && controller.CanBuildReload(); }));
    REQUIRE(controller.State().Result.Kind == Outcome::Failed);
    REQUIRE(controller.PlayState().Generation == generation);
    WriteScript(textPath, text);
    Button(workspace, QStringLiteral("Reload asset"))->click();
    controller.CookScripts();
    REQUIRE(Await([&]() { return controller.State().Busy() == false && controller.CanBuildReload(); }) == true);
    REQUIRE(controller.State().Result.Kind == Outcome::Success);
    CHECK(workspace.GetCookEntries().isEmpty() == true);
    workspace.findChild<QComboBox*>(QStringLiteral("scriptAssets"))->setCurrentIndex(0);
    controller.BuildReload();
    const bool reloaded =
        Await([&]() { return controller.PlayState().Generation != generation && controller.CanBuildReload(); });
    INFO(controller.JobDetails().toStdString());
    INFO(controller.Log().Text().toStdString());
    REQUIRE(reloaded);
    InspectScripts(workspace, controller);
    REQUIRE(controller.PlayState().ScriptStatus.value(QStringLiteral("execution")) != execution);
    REQUIRE(controller.PlayState().ScriptStatus.value(QStringLiteral("interactions")).toInt() == 1);
    REQUIRE(Button(workspace, QStringLiteral("Set breakpoint"))->isEnabled());
    workspace.Send(QStringLiteral("interact"));
    REQUIRE(Await(
        [&]() { return controller.PlayState().ScriptStatus.value(QStringLiteral("interactions")).toInt() == 3; }));
    auto stale = controller.PlayState().ScriptStatus;
    QJsonObject command{{QStringLiteral("version"), 1},
                        {QStringLiteral("action"), QStringLiteral("continue")},
                        {QStringLiteral("session"), stale.value(QStringLiteral("session"))},
                        {QStringLiteral("execution"), execution},
                        {QStringLiteral("stop"), oldStop}};
    controller.ScriptCommand(command);
    REQUIRE(Await([&]() { return controller.PlayState().ScriptMessage.startsWith(QStringLiteral("InvalidRequest")); }));
    REQUIRE(controller.PlayState().ScriptStatus.value(QStringLiteral("interactions")).toInt() == 3);
    auto* assets = workspace.findChild<QComboBox*>(QStringLiteral("scriptAssets"));
    CodeEditor* source = workspace.findChild<CodeEditor*>(QStringLiteral("scriptText"));
    REQUIRE(assets != nullptr);
    REQUIRE(source != nullptr);
    assets->setCurrentIndex(1);
    const QTextCursor anchor = source->document()->find(QStringLiteral("amount += 1"));
    REQUIRE(anchor.isNull() == false);
    const ludus::foundation::int32 authoredLine = anchor.blockNumber() + 1;
    source->setTextCursor(anchor);
    REQUIRE(Button(workspace, QStringLiteral("Set breakpoint"))->isEnabled());
    Button(workspace, QStringLiteral("Set breakpoint"))->click();
    REQUIRE(Await([&]() {
        const PlaySnapshot& play = controller.PlayState();
        return play.ScriptBusy == false && play.ScriptAction == QStringLiteral("breakpoint") &&
               play.ScriptStatus.value(QStringLiteral("resolved_line")).toInt() > 0;
    }));
    announcements->setChecked(true);
    workspace.activateWindow();
    REQUIRE(QTest::qWaitForWindowActive(&workspace));
    source->setFocus();
    REQUIRE(source->hasFocus() == true);
    workspace.Send(QStringLiteral("interact"));
    REQUIRE(Await([&]() { return controller.PlayState().ScriptPaused; }));
    REQUIRE(controller.PlayState().ScriptStatus.value(QStringLiteral("interactions")).toInt() == 3);
    DebugInspection* inspection = workspace.findChild<DebugInspection*>(QStringLiteral("scriptDebug"));
    QTreeWidget* variables = workspace.findChild<QTreeWidget*>(QStringLiteral("debugVariables"));
    REQUIRE(inspection != nullptr);
    REQUIRE(variables != nullptr);
    CHECK(source->hasFocus() == true);
    QLineEdit* watches = inspection->findChild<QLineEdit*>();
    REQUIRE(watches != nullptr);
    watches->setText(QStringLiteral("amount, input"));
    REQUIRE(stack->topLevelItemCount() >= 2);
    CHECK(stack->topLevelItem(0)->text(0) == QStringLiteral("keepAmount"));
    CHECK(inspection->GetInlineValues().contains(QStringLiteral("amount = 1")));
    CHECK(inspection->GetInlineValues().contains(QStringLiteral("input = 1")));
    if (isCheckingSpeech == true)
    {
        constexpr int SPEECH_SETTLE_MILLISECONDS = 8000;
        QTest::qWait(SPEECH_SETTLE_MILLISECONDS);
    }
    QTest::keyClick(source, Qt::Key_F9, Qt::ShiftModifier);
    REQUIRE(stack->hasFocus() == true);
    REQUIRE(stack->topLevelItemCount() == 2);
    QTest::keyClick(stack, Qt::Key_End);
    REQUIRE(Await([&]() { return inspection->GetFrameIndex() == 1; }));
    CHECK(variables->topLevelItemCount() == 0);
    CHECK(inspection->GetInlineValues().contains(QStringLiteral("amount = unavailable")));
    QTest::keyClick(stack, Qt::Key_Home);
    REQUIRE(Await([&]() { return inspection->GetFrameIndex() == 0; }));
    QTest::keyClick(stack, Qt::Key_F9, Qt::ControlModifier | Qt::ShiftModifier);
    REQUIRE(variables->hasFocus() == true);
    QTest::keyClick(variables, Qt::Key_Home);
    REQUIRE(variables->currentItem() != nullptr);
    CHECK(variables->currentItem()->text(1) == QStringLiteral("1"));
    REQUIRE(source->GetDebugLine() == authoredLine);
    const QJsonValue sourceStop = getStatus().value(QStringLiteral("stop"));
    workspace.Send(QStringLiteral("into"));
    REQUIRE(Await([&]() { return getStatus().value(QStringLiteral("stop")) != sourceStop; }));
    CHECK(inspection->GetInlineValues().contains(QStringLiteral("amount = 2")));
    const QJsonValue helperStop = getStatus().value(QStringLiteral("stop"));
    workspace.Send(QStringLiteral("out"));
    REQUIRE(Await([&]() { return getStatus().value(QStringLiteral("stop")) != helperStop; }));
    CHECK(inspection->GetInlineValues().contains(QStringLiteral("amount = 1")));
    CHECK(inspection->GetInlineValues().contains(QStringLiteral("input = unavailable")));
    workspace.Send(QStringLiteral("continue"));
    REQUIRE(Await([&]() { return controller.PlayState().ScriptPaused == false; }));
    CHECK(inspection->GetInlineValues().isEmpty());
    source->setTextCursor(anchor);
    Button(workspace, QStringLiteral("Clear breakpoint"))->click();
    REQUIRE(Await([&]() { return source->GetBreakpointMarkers().isEmpty(); }));
    const QTextCursor comment = source->document()->find(QStringLiteral("demonstrate a relocated breakpoint"));
    REQUIRE(comment.isNull() == false);
    source->setTextCursor(comment);
    Button(workspace, QStringLiteral("Set breakpoint"))->click();
    REQUIRE(Await([&]() {
                const QList<CodeBreakpointMarker>& markers = source->GetBreakpointMarkers();
                return markers.size() == 1 && markers.constFirst().IsVerified &&
                       markers.constFirst().Line == authoredLine;
            }) == true);
    announcements->setChecked(false);
    source->setFocus();
    REQUIRE(source->hasFocus() == true);
    workspace.Send(QStringLiteral("interact"));
    REQUIRE(Await([&]() { return controller.PlayState().ScriptPaused; }));
    CHECK(getStatus().value(QStringLiteral("stop")) != sourceStop);
    CHECK(stack->topLevelItemCount() >= 2);
    CHECK(source->hasFocus() == true);
    announcements->setChecked(true);
    CHECK(source->toPlainText() == QString::fromUtf8(text));
    CHECK(workspace.CanUndo() == false);
    REQUIRE(source->GetDebugLine() == authoredLine);
    source->appendPlainText(QStringLiteral("-- draft while paused"));
    REQUIRE(source->GetDebugLine() == 0);
    Button(workspace, QStringLiteral("Undo"))->click();
    REQUIRE_FALSE(workspace.Dirty());
    REQUIRE(source->GetDebugLine() == authoredLine);
    workspace.Send(QStringLiteral("restart"));
    REQUIRE(Await([&]() { return controller.PlayState().ScriptPaused == false; }));
    REQUIRE(controller.PlayState().ScriptStatus.value(QStringLiteral("interactions")).toInt() == 0);
    if (isCheckingSpeech == true)
    {
        announcements->setChecked(false);
    }
    const QTextCursor afterRequest = source->document()->find(QStringLiteral("if result.Status"));
    REQUIRE(afterRequest.isNull() == false);
    QPushButton* setBreakpoint = Button(workspace, QStringLiteral("Set breakpoint"));
    REQUIRE(Await([&]() { return setBreakpoint->isEnabled() == true; }));
    source->setTextCursor(afterRequest);
    setBreakpoint->click();
    REQUIRE(Await([&]() {
                const QList<CodeBreakpointMarker>& markers = source->GetBreakpointMarkers();
                return markers.size() == 2 && markers.constFirst().IsVerified == true &&
                       markers.constLast().IsVerified == true;
            }) == true);
    QSpinBox* amount = workspace.findChild<QSpinBox*>();
    REQUIRE(amount != nullptr);
    amount->setValue(2);
    workspace.Send(QStringLiteral("interact"));
    REQUIRE(Await([&]() { return source->GetDebugLine() == authoredLine; }));
    const QJsonValue invocation = getStatus().value(QStringLiteral("invocation_tick"));
    CHECK(getStatus().value(QStringLiteral("staged_commands")).toInt(-1) == 0);
    CHECK(getStatus().value(QStringLiteral("door_open")).toBool() == false);
    workspace.Send(QStringLiteral("continue"));
    REQUIRE(Await([&]() { return source->GetDebugLine() == afterRequest.blockNumber() + 1; }));
    CHECK(getStatus().value(QStringLiteral("invocation_tick")) == invocation);
    CHECK(getStatus().value(QStringLiteral("staged_commands")).toInt(-1) == 1);
    CHECK(getStatus().value(QStringLiteral("door_open")).toBool() == false);
    QLabel* stopDetails = workspace.findChild<QLabel*>(QStringLiteral("debugStop"));
    REQUIRE(stopDetails != nullptr);
    CHECK(stopDetails->text().contains(QStringLiteral("Commands staged for this invocation 1")));
    CHECK(stopDetails->text().contains(QStringLiteral("Committed door state closed")));
    source->setTextCursor(afterRequest);
    Button(workspace, QStringLiteral("Clear breakpoint"))->click();
    REQUIRE(Await([&]() { return source->GetBreakpointMarkers().size() == 1; }));
    workspace.Send(QStringLiteral("continue"));
    REQUIRE(Await([&]() { return controller.PlayState().ScriptPaused == false; }));
    CHECK(getStatus().value(QStringLiteral("tick")) == invocation);
    CHECK(getStatus().value(QStringLiteral("door_open")).toBool() == true);
    CHECK(stopDetails->text().contains(QStringLiteral("Committed door state open")));
    announcements->setChecked(true);
    if (nativeJourney.isEmpty() == false)
    {
        REQUIRE(FindPinnedLldbDap().isEmpty() == false);
        const QJsonValue previousExecution = getStatus().value(QStringLiteral("execution"));
        workspace.Send(QStringLiteral("restart"));
        REQUIRE(Await([&]() { return getStatus().value(QStringLiteral("execution")) != previousExecution; }));
        QPushButton* clearBreakpoint = Button(workspace, QStringLiteral("Clear breakpoint"));
        REQUIRE(Await([&]() {
                    const QList<CodeBreakpointMarker>& markers = source->GetBreakpointMarkers();
                    return clearBreakpoint->isEnabled() == true && markers.size() == 1 &&
                           markers.constFirst().IsVerified == true;
                }) == true);
        source->setTextCursor(source->document()->find(QStringLiteral("amount += 1")));
        clearBreakpoint->click();
        REQUIRE(Await([&]() { return source->GetBreakpointMarkers().isEmpty(); }));
        CodeEditorArea code;
        NativeDebugWorkspace native(controller, code);
        code.SetProject(project.path(), 1);
        const QString nativeSource = project.filePath(QStringLiteral("src/game.cpp"));
        REQUIRE(code.OpenFile(nativeSource, false));
        CodeDocumentTab* tab = code.GetActiveTabOrNull();
        REQUIRE(tab != nullptr);
        CodeEditor& nativeEditor = tab->GetEditor();
        const QTextCursor nativeAnchor =
            nativeEditor.document()->find(QStringLiteral("status = owner.Scripts.BeginDebug"));
        REQUIRE(nativeAnchor.isNull() == false);
        nativeEditor.setTextCursor(nativeAnchor);
        Q_EMIT nativeEditor.BreakpointLineRequested(nativeAnchor.blockNumber() + 1);
        const int nonExecutableLine = nativeEditor.document()->blockCount();
        Q_EMIT nativeEditor.BreakpointLineRequested(nonExecutableLine);
        QTimer::singleShot(0, []() {
            QDialog* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget());
            REQUIRE(dialog != nullptr);
            QLineEdit* condition = dialog->findChild<QLineEdit*>();
            REQUIRE(condition != nullptr);
            condition->setText(QStringLiteral("amount == 2"));
            QDialogButtonBox* buttons = dialog->findChild<QDialogButtonBox*>();
            REQUIRE(buttons != nullptr);
            buttons->button(QDialogButtonBox::Ok)->click();
        });
        Button(native, QStringLiteral("Breakpoint Details"))->click();
        Button(native, QStringLiteral("Attach to Live Play"))->click();
        QPushButton* disconnect = Button(native, QStringLiteral("Disconnect"));
        REQUIRE(disconnect != nullptr);
        QLabel* nativeStatus = native.findChild<QLabel*>(QStringLiteral("debugStop"));
        REQUIRE(nativeStatus != nullptr);
        REQUIRE(Await([&]() {
                    const QList<CodeBreakpointMarker>& markers = nativeEditor.GetBreakpointMarkers();
                    return markers.size() == 2 && markers.constFirst().IsVerified == true &&
                           markers.constLast().Description.contains(QStringLiteral("Waiting")) == false &&
                           (nativeStatus->text().contains(QStringLiteral("Attached to GameHost")) ||
                            nativeStatus->text().contains(QStringLiteral("GameHost running")));
                }) == true);
        const CodeBreakpointMarker binding = nativeEditor.GetBreakpointMarkers().constLast();
        if (binding.IsVerified == true)
        {
            CHECK(binding.Line != nonExecutableLine);
        }
        else
        {
            CHECK(binding.Description.isEmpty() == false);
        }
        QPushButton* interact = Button(workspace, QStringLiteral("Interact"));
        REQUIRE(interact != nullptr);
        REQUIRE(Await([&]() { return interact->isEnabled() == true; }));
        amount->setValue(1);
        interact->click();
        REQUIRE(controller.PlayState().ScriptBusy == true);
        const bool hasCompletedFirst = Await([&]() {
            return getStatus().value(QStringLiteral("interactions")).toInt() == 1 &&
                   getStatus().value(QStringLiteral("tick")).toString().endsWith(QLatin1Char('1'));
        });
        CAPTURE(QString::fromUtf8(QJsonDocument(getStatus()).toJson(QJsonDocument::Compact)).toStdString());
        CAPTURE(controller.PlayState().ScriptMessage.toStdString(), nativeStatus->text().toStdString());
        REQUIRE(hasCompletedFirst);
        CHECK(nativeEditor.GetDebugLine() == 0);
        CHECK(getStatus().value(QStringLiteral("door_open")).toBool() == false);
        CHECK(getStatus().value(QStringLiteral("tick")).toString().endsWith(QLatin1Char('1')));
        REQUIRE(Await([&]() { return interact->isEnabled() == true; }));
        amount->setValue(2);
        interact->click();
        REQUIRE(controller.PlayState().ScriptBusy == true);
        DebugInspection* nativeInspection = native.findChild<DebugInspection*>();
        REQUIRE(nativeInspection != nullptr);
        QLineEdit* nativeWatches = nativeInspection->findChild<QLineEdit*>();
        REQUIRE(nativeWatches != nullptr);
        nativeWatches->setText(QStringLiteral("amount"));
        REQUIRE(Await([&]() { return nativeEditor.GetDebugLine() == nativeAnchor.blockNumber() + 1; }));
        REQUIRE(Await([&]() { return nativeInspection->GetInlineValues().contains(QStringLiteral("amount = 2")); }));
        CHECK(code.HasDirtyBuffers() == false);
        Button(native, QStringLiteral("Continue"))->click();
        REQUIRE(Await([&]() { return controller.PlayState().ScriptBusy == false; }));
        CHECK(getStatus().value(QStringLiteral("applied")).toInt() == 1);
        CHECK(getStatus().value(QStringLiteral("tick")).toString().endsWith(QLatin1Char('2')));
        disconnect->click();
        REQUIRE(Await([&]() { return Button(native, QStringLiteral("Attach to Live Play"))->isEnabled(); }));
        CHECK(nativeInspection->GetInlineValues().isEmpty());
    }

    controller.Stop();
    REQUIRE(Await([&]() { return controller.PlayState().Phase == PlayPhase::Stopped && controller.CanPlay(); }));
    REQUIRE(controller.PlayState().ScriptStatus.isEmpty());
    REQUIRE(
        controller.Log().Text().contains(QStringLiteral("S5 behavior VM retired before native module lease release")));
}

TEST_CASE("editor captures Play and returns to its debugger bookmark", "[.script-journey]")
{
    REQUIRE(qEnvironmentVariable("LUDUS_SDK_PREFIX").isEmpty() == false);
    QTemporaryDir project;
    REQUIRE(project.isValid());
    const auto root = QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT);
    CopyScriptedGame(root, project);
    const auto descriptor = project.filePath(QStringLiteral("ludus.project.json"));
    RunHeadless(descriptor);
    EditorController controller({QString::fromUtf8(LUDUS_TEST_PYTHON),
                                 QDir(root).filePath(QStringLiteral("scripts/python/editor_tool.py")),
                                 root});
    PlayCleanup cleanup{controller, project.path()};
    ScriptWorkspace workspace(&controller);
    workspace.resize(1100, 850);
    workspace.show();
    controller.OpenProject(descriptor);
    REQUIRE(Await([&]() { return controller.State().Busy() == false && controller.Caps().CanProjectSetup; }));
    controller.SetupProject(qEnvironmentVariable("LUDUS_SDK_PREFIX"), {}, false);
    REQUIRE(Await([&]() { return controller.State().Busy() == false && controller.Caps().CanProjectSetup; }));
    INFO(controller.JobDetails().toStdString());
    REQUIRE(controller.State().Result.Kind == Outcome::Success);
    workspace.SetProject(project.path(), project.path(), QStringLiteral("linux-clang-development"));
    controller.CookScripts();
    REQUIRE(Await([&]() { return controller.State().Busy() == false && controller.CanPlay(); }));
    REQUIRE(controller.State().Result.Kind == Outcome::Success);
    controller.Play();
    REQUIRE(Await([&]() { return controller.PlayState().Phase == PlayPhase::Running; }));
    InspectScripts(workspace, controller);

    const auto getStatus = [&controller]() { return controller.PlayState().ScriptStatus; };
    auto* nodes = workspace.findChild<QTableWidget*>(QStringLiteral("scriptNodes"));
    REQUIRE(nodes != nullptr);
    const QString conditionNode = QStringLiteral("0000000000000030");
    ludus::foundation::int32 conditionRow = -1;
    for (ludus::foundation::int32 i = 0; i < nodes->rowCount(); ++i)
    {
        if (nodes->item(i, 0)->text() == conditionNode)
        {
            conditionRow = i;
        }
    }
    REQUIRE(conditionRow >= 0);
    nodes->setCurrentCell(conditionRow, 0);
    // The saved sample opens the door on the second of three presses.
    constexpr int CAPTURED_INTERACTIONS = 3;
    for (int i = 1; i <= CAPTURED_INTERACTIONS; ++i)
    {
        workspace.Send(QStringLiteral("interact"));
        REQUIRE(Await([&]() { return getStatus().value(QStringLiteral("interactions")).toInt() == i; }));
    }
    QPushButton* capture = Button(workspace, QStringLiteral("Capture Play"));
    QPushButton* replay = Button(workspace, QStringLiteral("Replay to Bookmark"));
    QLabel* status = workspace.findChild<QLabel*>(QStringLiteral("playCaptureStatus"));
    REQUIRE(capture != nullptr);
    REQUIRE(replay != nullptr);
    REQUIRE(status != nullptr);
    REQUIRE(Await([&]() { return capture->isEnabled(); }));

    // The opt-in summary counts this execution's inputs and door decisions without changing the game.
    QPushButton* summarize = Button(workspace, QStringLiteral("Summarize Rule Activity"));
    QLabel* activity = workspace.findChild<QLabel*>(QStringLiteral("playRuleActivity"));
    REQUIRE(summarize != nullptr);
    REQUIRE(activity != nullptr);
    const QString capturedExecution = getStatus().value(QStringLiteral("execution")).toString();
    summarize->click();
    REQUIRE(Await([&]() { return activity->text().isEmpty() == false && capture->isEnabled(); }));
    CHECK(activity->text().startsWith(QStringLiteral("Execution %1: 3 fresh inputs").arg(capturedExecution)));
    CHECK(activity->text().contains(QStringLiteral("1 door commands admitted")));
    CHECK(getStatus().value(QStringLiteral("interactions")).toInt() == CAPTURED_INTERACTIONS);

    // Without the reviewer's statement the capture is saved but marked incomplete and refused.
    capture->click();
    REQUIRE(Await([&]() { return status->text().startsWith(QStringLiteral("Play capture saved")); }));
    CHECK(status->text().contains(QStringLiteral("marked incomplete")));
    CHECK(status->text().contains(QStringLiteral("expected command count")));
    REQUIRE(QFile::exists(GetPlayCapturePath(project.path())));
    replay->click();
    CHECK(status->text().startsWith(QStringLiteral("Capture is incomplete")));
    CHECK(getStatus().value(QStringLiteral("interactions")).toInt() == CAPTURED_INTERACTIONS);

    QSpinBox* commands = workspace.findChild<QSpinBox*>(QStringLiteral("playCaptureCommands"));
    QSpinBox* tick = workspace.findChild<QSpinBox*>(QStringLiteral("playCaptureTick"));
    REQUIRE(commands != nullptr);
    REQUIRE(tick != nullptr);
    commands->setValue(1);
    tick->setValue(2);
    capture->click();
    REQUIRE(Await([&]() { return status->text().endsWith(QStringLiteral("complete.")); }));
    QJsonObject saved;
    QString message;
    REQUIRE(ReadPlayCapture(GetPlayCapturePath(project.path()), saved, message));
    const PlayCaptureBookmark bookmark = GetPlayCaptureBookmark(saved);
    CHECK(bookmark.Interaction == CAPTURED_INTERACTIONS);
    REQUIRE(bookmark.Line > 0);

    // Replace the last press with a locked interaction. Refuse it before restarting the execution.
    QJsonObject locked = saved;
    QJsonArray events = saved.value(QStringLiteral("events")).toArray();
    constexpr int LOCKED_PRESS = 5;
    REQUIRE(events.size() >= 2);
    REQUIRE(events.at(events.size() - 2).toArray().at(0).toString() == QStringLiteral("interact"));
    events.replace(events.size() - 2, QJsonArray{QStringLiteral("edge"), CAPTURED_INTERACTIONS, LOCKED_PRESS});
    locked.insert(QStringLiteral("events"), events);
    REQUIRE(WritePlayCapture(GetPlayCapturePath(project.path()), locked, message));
    replay->click();
    CHECK(status->text().contains(QStringLiteral("Cannot replay press 3")));
    CHECK(status->text().contains(QStringLiteral("Space alone")));
    CHECK(controller.PlayState().ScriptBusy == false);
    CHECK(getStatus().value(QStringLiteral("execution")).toString() == capturedExecution);
    CHECK(getStatus().value(QStringLiteral("interactions")).toInt() == CAPTURED_INTERACTIONS);
    REQUIRE(WritePlayCapture(GetPlayCapturePath(project.path()), saved, message));

    // Two replays reach the same stop; resuming each matches the uninterrupted run.
    QList<QJsonObject> stops;
    for (int attempt = 0; attempt < 2; ++attempt)
    {
        REQUIRE(Await([&]() { return replay->isEnabled(); }));
        replay->click();
        REQUIRE(Await([&]() { return status->text().startsWith(QStringLiteral("Stopped at the bookmark")); }));
        const QJsonObject stop = getStatus();
        CHECK(controller.PlayState().ScriptPaused == true);
        CHECK(
            stop.value(QStringLiteral("frames")).toArray().at(0).toObject().value(QStringLiteral("line")).toInteger() ==
            bookmark.Line);
        CHECK(stop.value(QStringLiteral("interactions")).toInt() == CAPTURED_INTERACTIONS - 1);
        CHECK(stop.value(QStringLiteral("invocation_tick")).toString().endsWith(QLatin1Char('3')));
        CHECK(stop.value(QStringLiteral("staged_commands")).toInt(-1) == 0);
        stops.append(QJsonObject{{QStringLiteral("frames"), stop.value(QStringLiteral("frames"))},
                                 {QStringLiteral("tick"), stop.value(QStringLiteral("tick"))},
                                 {QStringLiteral("interactions"), stop.value(QStringLiteral("interactions"))},
                                 {QStringLiteral("applied"), stop.value(QStringLiteral("applied"))}});
        workspace.Send(QStringLiteral("continue"));
        REQUIRE(Await([&]() { return status->text().startsWith(QStringLiteral("Resumed replay matches")); }));
    }
    CHECK(stops.at(0) == stops.at(1));

    // A reloaded package no longer matches the capture: replay reports it and asks for a new capture.
    nodes->item(conditionRow, 2)->setText(QStringLiteral("3"));
    REQUIRE(workspace.Save());
    controller.CookScripts();
    REQUIRE(Await([&]() { return controller.State().Busy() == false && controller.CanBuildReload(); }));
    REQUIRE(controller.State().Result.Kind == Outcome::Success);
    const auto generation = controller.PlayState().Generation;
    controller.BuildReload();
    REQUIRE(Await([&]() { return controller.PlayState().Generation != generation && controller.CanBuildReload(); }));
    workspace.Send(QStringLiteral("inspect"));
    REQUIRE(Await([&]() { return replay->isEnabled(); }));
    replay->click();
    CHECK(status->text().startsWith(QStringLiteral("Capture does not match this package")));
    CHECK(status->text().contains(QStringLiteral("Capture Play again")));
    // After the reload the summary starts a new execution and keeps the earlier one's counts beside its identity.
    summarize->click();
    REQUIRE(Await([&]() { return activity->text().count(QLatin1Char('\n')) == 1 && summarize->isEnabled(); }));
    CHECK(activity->text().contains(QStringLiteral("Execution %1: 3 fresh inputs").arg(capturedExecution)));
}

TEST_CASE("Luau completes the hosted binding and formats the authored draft", "[editor][luau-lsp]")
{
    const QString python = qEnvironmentVariable("LUDUS_EDITOR_SCRIPT_TEST_PYTHON");
    if (python.isEmpty() == true)
    {
        SKIP("Set LUDUS_EDITOR_SCRIPT_TEST_PYTHON and install the pinned tools with ./init.sh --with-scripting");
    }
    const QDir root(QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT));
    const QDir sample(root.filePath(QStringLiteral("examples/scripted-game")));
    QTemporaryDir project;
    REQUIRE(project.isValid() == true);
    REQUIRE(QDir(project.path()).mkdir(QStringLiteral("behaviors")) == true);
    for (const QString& path : {QStringLiteral("ludus.scripts.json"),
                                QStringLiteral("behaviors/package.json"),
                                QStringLiteral("behaviors/contract.json"),
                                QStringLiteral("behaviors/encounter.json"),
                                QStringLiteral("behaviors/encounter.luau"),
                                QStringLiteral("behaviors/finish.luau")})
    {
        REQUIRE(QFile::copy(sample.filePath(path), project.filePath(path)) == true);
    }
    EditorController controller({ .PythonPath = python, .AdapterPath = {}, .ToolingRoot = root.absolutePath() });
    ScriptWorkspace workspace(&controller);
    workspace.show();
    workspace.SetProject(project.path(), project.path(), QStringLiteral("macos-clang-development"));
    QComboBox* assets = workspace.findChild<QComboBox*>(QStringLiteral("scriptAssets"));
    REQUIRE(assets != nullptr);
    assets->setCurrentIndex(1);
    CodeEditor* editor = workspace.findChild<CodeEditor*>(QStringLiteral("scriptText"));
    REQUIRE(editor != nullptr);
    editor->setFocus();
    const QString binding = QStringLiteral("RequestDoorOpen");
    const QString source = editor->toPlainText();
    const qsizetype index = source.indexOf(binding);
    REQUIRE(index >= 0);
    QTextCursor cursor = editor->textCursor();
    cursor.setPosition(static_cast<ludus::foundation::int32>(index));
    cursor.setPosition(static_cast<ludus::foundation::int32>(index + binding.size()), QTextCursor::KeepAnchor);
    editor->setTextCursor(cursor);
    QTest::keyClicks(editor, QStringLiteral("RequestD"));
    QAction* complete = editor->findChild<QAction*>(QStringLiteral("codeEditorComplete"));
    REQUIRE(complete != nullptr);
    complete->trigger();
    QListWidget* candidates = editor->findChild<QListWidget*>(QStringLiteral("codeCompletionList"));
    REQUIRE(candidates != nullptr);
    REQUIRE(Await([&]() {
                return candidates->isVisible() == true && candidates->currentItem() != nullptr &&
                       candidates->currentItem()->text().startsWith(binding) == true;
            }) == true);
    CHECK(editor->GetCompletionDocumentation().contains(QStringLiteral("offline SDK reference")) == true);
    QTest::keyClick(editor, Qt::Key_Return);
    CHECK(editor->toPlainText() == source);
    cursor = editor->textCursor();
    cursor.setPosition(static_cast<ludus::foundation::int32>(index + 1));
    editor->setTextCursor(cursor);
    QPushButton* example = workspace.findChild<QPushButton*>(QStringLiteral("scriptBindingExample"));
    REQUIRE(example != nullptr);
    example->click();
    QTextBrowser* guide = workspace.findChild<QTextBrowser*>();
    REQUIRE(guide != nullptr);
    CHECK(guide->toPlainText().contains(QStringLiteral("RequestDoorOpen(event.Target, config.Threshold)")) == true);
    guide->window()->close();
    editor->setFocus();
    cursor = editor->textCursor();
    const QString oldArgument = QStringLiteral("amount");
    const qsizetype argument = editor->toPlainText().indexOf(oldArgument, index);
    REQUIRE(argument > index);
    cursor.setPosition(static_cast<ludus::foundation::int32>(argument));
    cursor.setPosition(static_cast<ludus::foundation::int32>(argument + oldArgument.size()), QTextCursor::KeepAnchor);
    editor->setTextCursor(cursor);
    QTest::keyClicks(editor, QStringLiteral("config.Threshold"));
    CHECK(editor->toPlainText().contains(QStringLiteral("RequestDoorOpen(event.Target, config.Threshold)")) == true);
    cursor = editor->textCursor();
    cursor.setPosition(static_cast<ludus::foundation::int32>(index + 1));
    editor->setTextCursor(cursor);
    example->click();
    REQUIRE(workspace.findChild<QTextBrowser*>() != nullptr);
    workspace.findChild<QTextBrowser*>()->window()->close();
    editor->setFocus();
    cursor = editor->textCursor();
    cursor.movePosition(QTextCursor::Start);
    cursor.movePosition(QTextCursor::Down);
    cursor.movePosition(QTextCursor::StartOfLine);
    editor->setTextCursor(cursor);
    QTest::keyClicks(editor, QStringLiteral("local  answer=1"));
    QTest::keyClick(editor, Qt::Key_Return);
    const QString unformatted = editor->toPlainText();
    QAction* format = editor->findChild<QAction*>(QStringLiteral("codeEditorFormat"));
    REQUIRE(format != nullptr);
    format->trigger();
    REQUIRE(Await([&]() { return editor->toPlainText().contains(QStringLiteral("local answer = 1")); }) == true);
    workspace.Undo();
    CHECK(editor->toPlainText() == unformatted);
}

namespace
{
constexpr QStringView SCRIPT_PRESET = u"linux-clang-development";
constexpr QStringView GRAPH_ASSET = u"0000000000000100";
constexpr QStringView SOURCE_ASSET = u"0000000000000101";
/// Lines of encounter.luau that the fixture program runs, in order.
constexpr int FIRST_SCRIPT_LINE = 11;
constexpr int SECOND_SCRIPT_LINE = 12;
constexpr int LAST_SCRIPT_LINE = 13;
constexpr int BIND_WAIT_MILLISECONDS = 10000;

struct PausedScriptProgram
{
    /// Asset that the simulated host runs; its cooked evidence matches the saved project sources.
    QString Asset;
    /// Compiled [line, node] pairs in execution order.
    QJsonArray Lines;
    /// Script invocations that one advancing tick starts.
    int ScriptsPerTick = 1;
};

/// SHA-256 of a graph without its layout, as the cook records it. The sample's nodes and variables are sorted.
QString GetAuthoredGraphHash(const QByteArray& graph)
{
    QJsonObject value = QJsonDocument::fromJson(graph).object();
    value.remove(QStringLiteral("layout"));
    const QByteArray bytes = QJsonDocument(value).toJson(QJsonDocument::Compact);
    return QString::fromLatin1(QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex());
}

/// A cooked scripted-game copy whose Play supervisor is paused_script_host_fixture.py. The sample's own module
/// starts no script under Editor Pause, so a real session of it cannot reach a breakpoint through Step.
struct PausedScriptProject
{
    QTemporaryDir Directory;
    QString Package = QString(64, QLatin1Char('a'));

    PausedScriptProject()
    {
        REQUIRE(Directory.isValid());
        const QString root = QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT);
        CopyScriptedGame(root, Directory);
        REQUIRE(QDir(Directory.path()).mkpath(QStringLiteral("scripts/python")));
        REQUIRE(QFile::copy(QDir(root).filePath(QStringLiteral("apps/editor/tests/paused_script_host_fixture.py")),
                            Directory.filePath(QStringLiteral("scripts/python/play_tool.py"))));
        const QByteArray source = ReadScript(Directory.filePath(QStringLiteral("behaviors/encounter.luau")));
        const QByteArray graph = ReadScript(Directory.filePath(QStringLiteral("behaviors/encounter.json")));
        const QJsonObject sourceProgram{
            {QStringLiteral("asset"), SOURCE_ASSET.toString()},
            {QStringLiteral("authored"),
             QString::fromLatin1(QCryptographicHash::hash(source, QCryptographicHash::Sha256).toHex())},
            // Compiled line N is authored line N.
            {QStringLiteral("first_line"), 2}};
        const QJsonObject graphProgram{{QStringLiteral("asset"), GRAPH_ASSET.toString()},
                                       {QStringLiteral("authored"), GetAuthoredGraphHash(graph)},
                                       {QStringLiteral("first_line"), 2}};
        const QString output =
            Directory.filePath(QStringLiteral("out/build/") + SCRIPT_PRESET.toString() + QStringLiteral("/encounter"));
        REQUIRE(QDir().mkpath(QDir(output).filePath(Package)));
        WriteScript(QDir(output).filePath(QStringLiteral("current.json")),
                    QJsonDocument(QJsonObject{{QStringLiteral("key"), Package}}).toJson());
        WriteScript(QDir(output).filePath(Package + QStringLiteral("/evidence.json")),
                    QJsonDocument(QJsonObject{{QStringLiteral("key"), Package},
                                              {QStringLiteral("programs"), QJsonArray{graphProgram, sourceProgram}}})
                        .toJson());
    }

    void StartPlay(EditorController& inoutController, const PausedScriptProgram& program) const
    {
        PlayProcess* play = inoutController.findChild<PlayProcess*>();
        REQUIRE(play != nullptr);
        PlayLaunch launch;
        launch.Python = QString::fromUtf8(LUDUS_TEST_PYTHON);
        launch.ToolingRoot = Directory.path();
        launch.Epoch = 1;
        launch.StartRequest = {{QStringLiteral("type"), QStringLiteral("start")},
                               {QStringLiteral("asset"), program.Asset},
                               {QStringLiteral("package"), Package},
                               {QStringLiteral("lines"), program.Lines},
                               {QStringLiteral("scripts_per_tick"), program.ScriptsPerTick}};
        REQUIRE(play->Start(launch) == true);
        REQUIRE(Await([&]() { return inoutController.PlayState().Phase == PlayPhase::Running; }) == true);
    }
};

/// The source program: three executable lines without authored nodes.
PausedScriptProgram MakeSourceProgram(int scriptsPerTick = 1)
{
    return
    {
        .Asset = SOURCE_ASSET.toString(),
        .Lines = {QJsonArray{FIRST_SCRIPT_LINE, QString()},
                  QJsonArray{SECOND_SCRIPT_LINE, QString()},
                  QJsonArray{LAST_SCRIPT_LINE, QString()}},
        .ScriptsPerTick = scriptsPerTick,
    };
}

bool AwaitIdleDebugger(const EditorController& controller, bool isScriptPaused)
{
    return Await([&]() {
        const PlaySnapshot& play = controller.PlayState();
        return play.ScriptBusy == false && play.ScriptPaused == isScriptPaused &&
               play.ScriptStatus.value(QStringLiteral("partial")).toBool() == isScriptPaused;
    });
}

int GetStoppedLine(const EditorController& controller)
{
    return controller.PlayState()
        .ScriptStatus.value(QStringLiteral("frames"))
        .toArray()
        .at(0)
        .toObject()
        .value(QStringLiteral("line"))
        .toInt();
}

/// Sets a breakpoint through the editor's gutter request and waits until the host resolved it.
void BindBreakpoint(CodeEditor& inoutSource, int line)
{
    const qsizetype count = inoutSource.GetBreakpointMarkers().size();
    Q_EMIT inoutSource.BreakpointLineRequested(line);
    const bool isBound = QTest::qWaitFor(
        [&]() {
            const QList<CodeBreakpointMarker>& markers = inoutSource.GetBreakpointMarkers();
            return markers.size() == count + 1 && markers.constLast().IsVerified == true;
        },
        BIND_WAIT_MILLISECONDS);
    REQUIRE(inoutSource.GetBreakpointMarkers().size() == count + 1);
    INFO(inoutSource.GetBreakpointMarkers().constLast().Description.toStdString());
    REQUIRE(isBound == true);
}

void PausePlay(EditorController& inoutController)
{
    inoutController.PlayCommand(QStringLiteral("Pause"));
    REQUIRE(Await([&]() { return inoutController.PlayState().Phase == PlayPhase::Paused; }) == true);
}

/// Stops Play and waits until the supervisor process has exited.
void StopPlay(EditorController& inoutController)
{
    const PlayProcess* play = inoutController.findChild<PlayProcess*>();
    REQUIRE(play != nullptr);
    inoutController.Stop();
    REQUIRE(Await([&]() { return play->Active() == false; }) == true);
    CHECK(inoutController.PlayState().Phase == PlayPhase::Stopped);
}

/// Checks that every debugger control rests, as GameHost would reject its command.
void CheckDebuggerRests(const ScriptWorkspace& workspace)
{
    for (const QString& caption : {QStringLiteral("Inspect"),
                                   QStringLiteral("Interact"),
                                   QStringLiteral("Continue"),
                                   QStringLiteral("Into"),
                                   QStringLiteral("Over"),
                                   QStringLiteral("Out"),
                                   QStringLiteral("Restart behavior"),
                                   QStringLiteral("Set breakpoint"),
                                   QStringLiteral("Clear breakpoint"),
                                   QStringLiteral("Run to Cursor"),
                                   QStringLiteral("Step Over Node"),
                                   QStringLiteral("Capture Play"),
                                   QStringLiteral("Replay to Bookmark")})
    {
        INFO(caption.toStdString());
        const QPushButton* button = Button(workspace, caption);
        REQUIRE(button != nullptr);
        CHECK(button->isEnabled() == false);
    }
}

void ClickEnabled(const ScriptWorkspace& workspace, const QString& caption)
{
    INFO(caption.toStdString());
    QPushButton* button = Button(workspace, caption);
    REQUIRE(button != nullptr);
    REQUIRE(button->isEnabled() == true);
    button->click();
}
} // namespace

TEST_CASE("script debugger drives a script that a paused Step suspended", "[editor][scripts][paused-step]")
{
    const PausedScriptProject project;
    const QString root = project.Directory.path();
    EditorController controller({});
    ScriptWorkspace workspace(&controller);
    workspace.SetProject(root, root, SCRIPT_PRESET.toString());
    workspace.findChild<QComboBox*>(QStringLiteral("scriptAssets"))->setCurrentIndex(1);
    CodeEditor* source = workspace.findChild<CodeEditor*>(QStringLiteral("scriptText"));
    REQUIRE(source != nullptr);
    project.StartPlay(controller, MakeSourceProgram());
    BindBreakpoint(*source, FIRST_SCRIPT_LINE);

    // Editor Pause without a suspended script: nothing is sent, and the binding stays visible.
    PausePlay(controller);
    CheckDebuggerRests(workspace);
    CHECK(source->GetBreakpointMarkers().constFirst().IsVerified == true);
    controller.ScriptCommand({{QStringLiteral("version"), 1}, {QStringLiteral("action"), QStringLiteral("inspect")}});
    CHECK(controller.PlayState().ScriptBusy == false);
    // A breakpoint chosen now waits for the debugger instead of asking for Play to start.
    Q_EMIT source->BreakpointLineRequested(LAST_SCRIPT_LINE);
    REQUIRE(source->GetBreakpointMarkers().size() == 2);
    CHECK(source->GetBreakpointMarkers().constLast().IsVerified == false);
    CHECK(source->GetBreakpointMarkers().constLast().Description.contains(QStringLiteral("Resume Live Play")) == true);

    // The Busy reply does not say that a script stopped; the Editor asks, then inspects the stop.
    REQUIRE(controller.CanAdvancePausedPlay() == true);
    controller.PlayCommand(QStringLiteral("Step"));
    REQUIRE(AwaitIdleDebugger(controller, true) == true);
    CHECK(controller.PlayState().Phase == PlayPhase::Paused);
    CHECK(controller.CanAdvancePausedPlay() == false);
    CHECK(GetStoppedLine(controller) == FIRST_SCRIPT_LINE);
    CHECK(source->GetDebugLine() == FIRST_SCRIPT_LINE);
    REQUIRE(Await([&]() { return source->GetBreakpointMarkers().constLast().IsVerified; }) == true);

    ClickEnabled(workspace, QStringLiteral("Into"));
    REQUIRE(AwaitIdleDebugger(controller, true) == true);
    CHECK(GetStoppedLine(controller) == SECOND_SCRIPT_LINE);
    ClickEnabled(workspace, QStringLiteral("Continue"));
    REQUIRE(AwaitIdleDebugger(controller, true) == true);
    CHECK(GetStoppedLine(controller) == LAST_SCRIPT_LINE);
    source->setTextCursor(QTextCursor(source->document()->findBlockByNumber(LAST_SCRIPT_LINE - 1)));
    ClickEnabled(workspace, QStringLiteral("Clear breakpoint"));
    REQUIRE(Await([&]() { return source->GetBreakpointMarkers().size() == 1; }) == true);
    ClickEnabled(workspace, QStringLiteral("Inspect"));
    REQUIRE(AwaitIdleDebugger(controller, true) == true);

    // The resumed script finishes the tick; Play stays paused for the next Step.
    ClickEnabled(workspace, QStringLiteral("Over"));
    REQUIRE(AwaitIdleDebugger(controller, false) == true);
    CHECK(controller.PlayState().Phase == PlayPhase::Paused);
    CHECK(controller.PlayState().ScriptMessage.isEmpty() == true);
    CHECK(source->GetDebugLine() == 0);
    CheckDebuggerRests(workspace);
    REQUIRE(controller.CanAdvancePausedPlay() == true);
    controller.PlayCommand(QStringLiteral("Step"));
    REQUIRE(AwaitIdleDebugger(controller, true) == true);
    CHECK(GetStoppedLine(controller) == FIRST_SCRIPT_LINE);
    ClickEnabled(workspace, QStringLiteral("Out"));
    REQUIRE(AwaitIdleDebugger(controller, true) == true);
    ClickEnabled(workspace, QStringLiteral("Continue"));
    REQUIRE(AwaitIdleDebugger(controller, false) == true);
    controller.PlayCommand(QStringLiteral("Resume"));
    REQUIRE(Await([&]() { return controller.PlayState().Phase == PlayPhase::Running; }) == true);
    CHECK(Button(workspace, QStringLiteral("Inspect"))->isEnabled() == true);
    CHECK(controller.PlayState().ScriptMessage.isEmpty() == true);
    StopPlay(controller);
}

TEST_CASE("script debugger finds the next script that stops in the same paused tick", "[editor][scripts][paused-step]")
{
    constexpr int SCRIPTS_PER_TICK = 2;
    const PausedScriptProject project;
    const QString root = project.Directory.path();
    EditorController controller({});
    ScriptWorkspace workspace(&controller);
    workspace.SetProject(root, root, SCRIPT_PRESET.toString());
    workspace.findChild<QComboBox*>(QStringLiteral("scriptAssets"))->setCurrentIndex(1);
    CodeEditor* source = workspace.findChild<CodeEditor*>(QStringLiteral("scriptText"));
    REQUIRE(source != nullptr);
    project.StartPlay(controller, MakeSourceProgram(SCRIPTS_PER_TICK));
    BindBreakpoint(*source, FIRST_SCRIPT_LINE);
    PausePlay(controller);
    controller.PlayCommand(QStringLiteral("Step"));
    REQUIRE(AwaitIdleDebugger(controller, true) == true);
    const QJsonValue firstStop = controller.PlayState().ScriptStatus.value(QStringLiteral("stop"));
    ClickEnabled(workspace, QStringLiteral("Continue"));
    REQUIRE(Await([&]() {
                const PlaySnapshot& play = controller.PlayState();
                return play.ScriptBusy == false && play.IsPausedInScript() == true &&
                       play.ScriptStatus.value(QStringLiteral("partial")).toBool() == true &&
                       play.ScriptStatus.value(QStringLiteral("stop")) != firstStop;
            }) == true);
    CHECK(source->GetDebugLine() == FIRST_SCRIPT_LINE);
    ClickEnabled(workspace, QStringLiteral("Continue"));
    REQUIRE(AwaitIdleDebugger(controller, false) == true);
    CHECK(controller.PlayState().Phase == PlayPhase::Paused);
    StopPlay(controller);
}

TEST_CASE("node stepping works on a script that a paused Step suspended", "[editor][scripts][paused-step]")
{
    constexpr int LAST_NODE_LINE = 23;
    const QString firstNode = QStringLiteral("0000000000000020");
    const QString secondNode = QStringLiteral("0000000000000030");
    const PausedScriptProject project;
    const QString root = project.Directory.path();
    EditorController controller({});
    ScriptWorkspace workspace(&controller);
    workspace.SetProject(root, root, SCRIPT_PRESET.toString());
    // Two compiled lines belong to the first node, so one node step takes two debugger steps.
    project.StartPlay(controller,
                      {
                          .Asset = GRAPH_ASSET.toString(),
                          .Lines = {QJsonArray{FIRST_SCRIPT_LINE, firstNode},
                                    QJsonArray{SECOND_SCRIPT_LINE, firstNode},
                                    QJsonArray{LAST_NODE_LINE, secondNode}},
                      });
    // The workspace inspects a new session on its own.
    REQUIRE(Await([&]() { return controller.PlayState().ScriptStatus.isEmpty() == false; }) == true);
    REQUIRE(AwaitIdleDebugger(controller, false) == true);
    const QJsonObject cursor = controller.PlayState().ScriptStatus;
    controller.ScriptCommand({{QStringLiteral("version"), 1},
                              {QStringLiteral("action"), QStringLiteral("breakpoint")},
                              {QStringLiteral("stop"), cursor.value(QStringLiteral("stop"))},
                              {QStringLiteral("line"), FIRST_SCRIPT_LINE},
                              {QStringLiteral("enabled"), true}});
    REQUIRE(AwaitIdleDebugger(controller, false) == true);
    PausePlay(controller);
    CheckDebuggerRests(workspace);
    controller.PlayCommand(QStringLiteral("Step"));
    REQUIRE(AwaitIdleDebugger(controller, true) == true);
    CHECK(GetStoppedLine(controller) == FIRST_SCRIPT_LINE);

    ClickEnabled(workspace, QStringLiteral("Step Over Node"));
    REQUIRE(Await([&]() {
                return GetStoppedLine(controller) == LAST_NODE_LINE &&
                       Button(workspace, QStringLiteral("Step Over Node"))->isEnabled() == true;
            }) == true);
    // The last node ends the invocation, which ends the node step without leaving Editor Pause.
    ClickEnabled(workspace, QStringLiteral("Step Over Node"));
    REQUIRE(AwaitIdleDebugger(controller, false) == true);
    CHECK(controller.PlayState().Phase == PlayPhase::Paused);
    CheckDebuggerRests(workspace);
    StopPlay(controller);
}

TEST_CASE("play capture reads a suspended script under Editor Pause but does not replay",
          "[editor][scripts][paused-step]")
{
    const PausedScriptProject project;
    const QString root = project.Directory.path();
    EditorController controller({});
    ScriptWorkspace workspace(&controller);
    workspace.SetProject(root, root, SCRIPT_PRESET.toString());
    workspace.findChild<QComboBox*>(QStringLiteral("scriptAssets"))->setCurrentIndex(1);
    CodeEditor* source = workspace.findChild<CodeEditor*>(QStringLiteral("scriptText"));
    REQUIRE(source != nullptr);
    project.StartPlay(controller, MakeSourceProgram());
    BindBreakpoint(*source, FIRST_SCRIPT_LINE);
    CHECK(Button(workspace, QStringLiteral("Replay to Bookmark"))->isEnabled() == true);
    PausePlay(controller);
    controller.PlayCommand(QStringLiteral("Step"));
    REQUIRE(AwaitIdleDebugger(controller, true) == true);
    // A replay restarts the behavior, after which the paused host accepts no further debugger command.
    CHECK(Button(workspace, QStringLiteral("Replay to Bookmark"))->isEnabled() == false);
    const QLabel* status = workspace.findChild<QLabel*>(QStringLiteral("playCaptureStatus"));
    REQUIRE(status != nullptr);
    ClickEnabled(workspace, QStringLiteral("Capture Play"));
    REQUIRE(Await([&]() { return status->text().isEmpty() == false; }) == true);
    CHECK(status->text().startsWith(QStringLiteral("Play capture saved")) == true);
    CHECK(controller.PlayState().IsPausedInScript() == true);
    StopPlay(controller);
}

TEST_CASE("Step and Resume explain why a suspended script holds them", "[editor][scripts][paused-step]")
{
    const PausedScriptProject project;
    EditorController controller({});
    MainWindow window(&controller, nullptr, project.Directory.filePath(QStringLiteral("layout.ini")));
    controller.OpenProject(project.Directory.filePath(QStringLiteral("ludus.project.json")));
    REQUIRE(controller.State().Document == DocumentState::ProjectLoaded);
    ScriptWorkspace* workspace = window.findChild<ScriptWorkspace*>();
    REQUIRE(workspace != nullptr);
    REQUIRE(window.GetDocumentWell().OpenDocument(workspace) == true);
    workspace->findChild<QComboBox*>(QStringLiteral("scriptAssets"))->setCurrentIndex(1);
    CodeEditor* source = workspace->findChild<CodeEditor*>(QStringLiteral("scriptText"));
    const QAction* step = window.findChild<QAction*>(QStringLiteral("play.step"));
    const QAction* resume = window.findChild<QAction*>(QStringLiteral("play.resume"));
    const QLabel* runtime = window.findChild<QLabel*>(QStringLiteral("runtimeStatus"));
    REQUIRE(source != nullptr);
    REQUIRE(step != nullptr);
    REQUIRE(resume != nullptr);
    REQUIRE(runtime != nullptr);
    project.StartPlay(controller, MakeSourceProgram());
    CHECK(step->isEnabled() == false);
    BindBreakpoint(*source, FIRST_SCRIPT_LINE);
    PausePlay(controller);
    CHECK(step->isEnabled() == true);
    CHECK(resume->isEnabled() == true);
    CHECK(step->toolTip().contains(QStringLiteral("one step")) == true);

    window.findChild<QAction*>(QStringLiteral("play.step"))->trigger();
    REQUIRE(AwaitIdleDebugger(controller, true) == true);
    const QString screenshot = qEnvironmentVariable("LUDUS_TEST_PAUSED_STEP_SCREENSHOT");
    if (screenshot.isEmpty() == false)
    {
        constexpr int SCREENSHOT_WIDTH = 1600;
        constexpr int SCREENSHOT_HEIGHT = 1000;
        window.resize(SCREENSHOT_WIDTH, SCREENSHOT_HEIGHT);
        window.show();
        QApplication::processEvents();
        REQUIRE(window.grab().save(screenshot) == true);
    }
    CHECK(step->isEnabled() == false);
    CHECK(resume->isEnabled() == false);
    CHECK(step->toolTip().contains(QStringLiteral("Continue or step it in Scripts")) == true);
    CHECK(resume->toolTip() == step->toolTip());
    CHECK(runtime->text().contains(QStringLiteral("Paused inside a script")) == true);
    CHECK(runtime->text().contains(QStringLiteral("Busy")) == false);

    ClickEnabled(*workspace, QStringLiteral("Continue"));
    REQUIRE(AwaitIdleDebugger(controller, false) == true);
    CHECK(step->isEnabled() == true);
    CHECK(resume->isEnabled() == true);
    CHECK(step->toolTip().contains(QStringLiteral("one step")) == true);
    CHECK(runtime->text().contains(QStringLiteral("Paused inside a script")) == false);
    StopPlay(controller);
}

namespace
{
constexpr ludus::foundation::int32 SCRIPT_LAYOUT_WIDTH = 1000;
constexpr ludus::foundation::int32 SCRIPT_LAYOUT_HEIGHT = 640;
constexpr ludus::foundation::int32 SCRIPT_NARROW_WIDTH = 560;
constexpr ludus::foundation::int32 SCRIPT_SHORT_HEIGHT = 320;
} // namespace

TEST_CASE("scripts tab with no script shows only its empty state", "[editor][scripts]")
{
    QTemporaryDir project;
    REQUIRE(project.isValid());
    EditorController controller({});
    ScriptWorkspace workspace(&controller);
    workspace.EnableScriptCreation();
    workspace.SetProject(project.path(), project.path(), QStringLiteral("linux-clang-development"));
    workspace.resize(SCRIPT_LAYOUT_WIDTH, SCRIPT_LAYOUT_HEIGHT);
    workspace.show();
    QApplication::processEvents();

    QWidget* emptyPage = workspace.findChild<QWidget*>(QStringLiteral("scriptEmptyPage"));
    StateView* emptyState = workspace.findChild<StateView*>(QStringLiteral("scriptEmptyState"));
    REQUIRE(emptyPage != nullptr);
    REQUIRE(emptyState != nullptr);
    CHECK(emptyPage->isVisibleTo(&workspace) == true);
    CHECK(emptyState->GetContent().Cause.contains(QStringLiteral("New Script...")) == true);
    // Check the wrapped height at the width the empty state actually has.
    CHECK(emptyState->height() >= emptyState->heightForWidth(emptyState->width()));
    for (QLabel* label : emptyState->findChildren<QLabel*>())
    {
        if (label->isVisibleTo(emptyState) == true && label->text().isEmpty() == false)
        {
            INFO(label->text().toStdString());
            const QRect bounds(label->mapTo(emptyPage, QPoint(0, 0)), label->size());
            CHECK(emptyPage->rect().contains(bounds) == true);
            CHECK(label->height() >= label->heightForWidth(label->width()));
        }
    }
    QPushButton* create = Button(workspace, QStringLiteral("New Script..."));
    REQUIRE(create != nullptr);
    CHECK(create->isVisibleTo(&workspace) == true);
    ludus::foundation::int32 requests = 0;
    QObject::connect(&workspace, &ScriptWorkspace::NewScriptRequested, &workspace, [&requests]() { ++requests; });
    create->click();
    CHECK(requests == 1);

    // The disabled asset, debugger and replay controls, and the stale-source-map warning, stay out of the way.
    QWidget* assetActions = workspace.findChild<QWidget*>(QStringLiteral("scriptAssetActions"));
    QWidget* toolsPane = workspace.findChild<QWidget*>(QStringLiteral("scriptToolsPane"));
    REQUIRE(assetActions != nullptr);
    REQUIRE(toolsPane != nullptr);
    CHECK(assetActions->isVisibleTo(&workspace) == false);
    CHECK(toolsPane->isVisibleTo(&workspace) == false);
    QLabel* status = workspace.findChild<QLabel*>(QStringLiteral("scriptStatus"));
    REQUIRE(status != nullptr);
    CHECK(status->isVisibleTo(&workspace) == false);
    for (QLabel* label : workspace.findChildren<QLabel*>())
    {
        if (label->isVisibleTo(&workspace) == true)
        {
            CHECK(label->text().contains(QStringLiteral("Source maps are stale")) == false);
        }
    }
}

TEST_CASE("scripts tab gives an open script most of the height and keeps its panels usable", "[editor][scripts]")
{
    QTemporaryDir project;
    REQUIRE(project.isValid());
    REQUIRE(QDir(project.path()).mkdir(QStringLiteral("behaviors")));
    const QDir sample(
        QDir(QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT)).filePath(QStringLiteral("examples/scripted-game")));
    for (const auto& name : {QStringLiteral("ludus.scripts.json"),
                             QStringLiteral("behaviors/package.json"),
                             QStringLiteral("behaviors/contract.json"),
                             QStringLiteral("behaviors/encounter.json"),
                             QStringLiteral("behaviors/encounter.luau"),
                             QStringLiteral("behaviors/finish.luau")})
    {
        REQUIRE(QFile::copy(sample.filePath(name), project.filePath(name)));
    }
    EditorController controller({});
    ScriptWorkspace workspace(&controller);
    workspace.resize(SCRIPT_LAYOUT_WIDTH, SCRIPT_LAYOUT_HEIGHT);
    workspace.show();
    workspace.SetProject(project.path(), project.path(), QStringLiteral("linux-clang-development"));
    REQUIRE(workspace.OpenAsset(QStringLiteral("0000000000000101")) == true);
    QApplication::processEvents();
    REQUIRE(workspace.GetPath().isEmpty() == false);

    QWidget* assetActions = workspace.findChild<QWidget*>(QStringLiteral("scriptAssetActions"));
    QWidget* editorPane = workspace.findChild<QWidget*>(QStringLiteral("scriptEditorPane"));
    QWidget* toolsPane = workspace.findChild<QWidget*>(QStringLiteral("scriptToolsPane"));
    QScrollArea* toolsScroll = workspace.findChild<QScrollArea*>(QStringLiteral("scriptToolsScroll"));
    QTabBar* tabs = workspace.findChild<QTabBar*>(QStringLiteral("scriptToolsTabs"));
    QToolButton* toggle = workspace.findChild<QToolButton*>(QStringLiteral("scriptToolsToggle"));
    QWidget* inspection = workspace.findChild<QWidget*>(QStringLiteral("scriptDebug"));
    QSplitter* splitter = workspace.findChild<QSplitter*>(QStringLiteral("scriptSplitter"));
    QWidget* debugger = workspace.findChild<QWidget*>(QStringLiteral("scriptDebuggerSection"));
    QWidget* replay = workspace.findChild<QWidget*>(QStringLiteral("scriptReplaySection"));
    REQUIRE(assetActions != nullptr);
    REQUIRE(editorPane != nullptr);
    REQUIRE(toolsPane != nullptr);
    REQUIRE(inspection != nullptr);
    REQUIRE(splitter != nullptr);
    REQUIRE(debugger != nullptr);
    REQUIRE(replay != nullptr);
    REQUIRE(toolsScroll != nullptr);
    REQUIRE(tabs != nullptr);
    REQUIRE(toggle != nullptr);
    CHECK(assetActions->isVisibleTo(&workspace) == true);
    CHECK(toolsPane->isVisibleTo(&workspace) == true);
    CHECK(splitter->indexOf(editorPane) == 0);
    CHECK(splitter->indexOf(toolsPane) == 1);
    CHECK(splitter->childrenCollapsible() == false);

    // Both groups are discoverable in one compact tab bar.
    REQUIRE(tabs->count() == 2);
    CHECK(tabs->tabText(0) == QStringLiteral("Debugger"));
    CHECK(tabs->tabText(1) == QStringLiteral("Replay and capture"));
    CHECK(tabs->isVisibleTo(&workspace) == true);
    CHECK(toolsPane->rect().contains(QRect(tabs->mapTo(toolsPane, QPoint(0, 0)), tabs->size())) == true);
    CHECK(editorPane->height() > toolsPane->height());

    toggle->click();
    QApplication::processEvents();
    CHECK(debugger->isVisibleTo(&workspace) == true);
    CHECK(replay->isVisibleTo(&workspace) == false);
    CHECK(editorPane->height() > toolsPane->height());
    CHECK(toolsPane->height() >= design::SIZE_CONTROL * 5);

    // Every control is still there once a script is open and the group containing it is selected.
    QStringList captions = GetScriptControlCaptions();
    captions << QStringLiteral("Luau tools") << QStringLiteral("Run to Cursor") << QStringLiteral("Capture Play")
             << QStringLiteral("Replay to Bookmark") << QStringLiteral("Summarize Rule Activity");
    for (const QString& caption : captions)
    {
        INFO(caption.toStdString());
        const bool isReplay = caption == QStringLiteral("Capture Play") ||
                              caption == QStringLiteral("Replay to Bookmark") ||
                              caption == QStringLiteral("Summarize Rule Activity");
        tabs->setCurrentIndex(isReplay == true ? 1 : 0);
        QAbstractButton* buttonOrNull = nullptr;
        for (QAbstractButton* button : workspace.findChildren<QAbstractButton*>())
        {
            if (button->text() == caption)
            {
                buttonOrNull = button;
            }
        }
        REQUIRE(buttonOrNull != nullptr);
        CHECK(buttonOrNull->isVisibleTo(&workspace) == true);
    }
    tabs->setCurrentIndex(0);
    QApplication::processEvents();

    CHECK(editorPane->minimumHeight() >= design::SIZE_HEADER * 4);
    CHECK(inspection->minimumHeight() >= design::SIZE_ROW * 8);

    // Dragging the splitter both ways keeps the minimum heights.
    splitter->setSizes({1, splitter->height()});
    QApplication::processEvents();
    CHECK(editorPane->height() >= editorPane->minimumHeight());
    splitter->setSizes({splitter->height(), 1});
    QApplication::processEvents();
    CHECK(toolsPane->height() >= toolsPane->minimumHeight());

    // A short, narrow tab keeps the minimum heights; the lower pane scrolls instead of crushing its panels.
    workspace.resize(SCRIPT_NARROW_WIDTH, SCRIPT_SHORT_HEIGHT);
    QApplication::processEvents();
    CHECK(editorPane->height() >= editorPane->minimumHeight());
    CHECK(toolsPane->height() >= toolsPane->minimumHeight());
    CHECK(inspection->height() >= inspection->minimumHeight());
    CHECK(toolsScroll->verticalScrollBar()->maximum() > 0);

    // The expectation spin boxes show "Not stated" in full, including in a narrow window.
    tabs->setCurrentIndex(1);
    for (const ludus::foundation::int32 width : {SCRIPT_NARROW_WIDTH, SCRIPT_LAYOUT_WIDTH})
    {
        workspace.resize(width, SCRIPT_LAYOUT_HEIGHT);
        QApplication::processEvents();
        for (const QString& name : {QStringLiteral("playCaptureCommands"), QStringLiteral("playCaptureTick")})
        {
            QSpinBox* spin = workspace.findChild<QSpinBox*>(name);
            INFO(name.toStdString());
            REQUIRE(spin != nullptr);
            QLineEdit* edit = spin->findChild<QLineEdit*>();
            REQUIRE(edit != nullptr);
            CHECK(spin->isVisibleTo(&workspace) == true);
            CHECK(spin->text() == QStringLiteral("Not stated"));
            constexpr ludus::foundation::int32 LINE_EDIT_PADDING = 4;
            CHECK(edit->width() >=
                  edit->fontMetrics().horizontalAdvance(QStringLiteral("Not stated")) + LINE_EDIT_PADDING);
        }
    }

    toggle->click();
    QApplication::processEvents();
    CHECK(toolsScroll->isVisibleTo(&workspace) == false);
    CHECK(toolsPane->height() == toolsPane->minimumHeight());
    CHECK(tabs->height() <= toolsPane->height());

    // Closing the project returns to the empty state without the script tools.
    workspace.SetProject({}, {}, {});
    workspace.Refresh();
    QApplication::processEvents();
    CHECK(toolsPane->isVisibleTo(&workspace) == false);
    CHECK(assetActions->isVisibleTo(&workspace) == false);
}
