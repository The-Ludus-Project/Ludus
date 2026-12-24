// Authoring render scripts in the Rendering workspace (RS5, issue 3894): the canvas with Properties hidden, node
// Details and the Scripts view share one undoable operation, and every problem and repair stays where it was raised.
#include "internal/code_editor.h"
#include "internal/render_graph_canvas.h"
#include "internal/render_script_actions.h"
#include "internal/render_script_panel.h"
#include "internal/renderer_workspace.h"
#include "render_script_fixture.h"

#include <QAction>
#include <QApplication>
#include <QComboBox>
#include <QContextMenuEvent>
#include <QDialog>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QPushButton>
#include <QTabWidget>
#include <QTimer>
#include <QTreeWidget>

namespace ludus::editor
{
#if defined(Q_OS_UNIX)
namespace
{
using namespace render_script_tests;
using namespace foundation;
const QString MAP = QStringLiteral("map");
const QString CONFIGURATION = QStringLiteral("Default");
const QString DRIVER = QStringLiteral("map_exposure");
const QString DRIVER_SOURCE = QStringLiteral("scripts/render/map_exposure.luau");
const QString DETAILS_ACTION = QStringLiteral("renderGraphEditNodeAction");

template <typename Widget>
Widget& Find(QWidget& inoutParent, const char* name)
{
    Widget* foundOrNull = inoutParent.findChild<Widget*>(QString::fromLatin1(name));
    INFO(name);
    REQUIRE(foundOrNull != nullptr);
    return *foundOrNull;
}

/// Run act on the next modal of a type, then check that it closed.
template <typename Dialog, typename Act>
void OnNextModal(QObject& inoutContext, Act act)
{
    QTimer::singleShot(0, &inoutContext, [act]() {
        Dialog* dialogOrNull = qobject_cast<Dialog*>(QApplication::activeModalWidget());
        REQUIRE(dialogOrNull != nullptr);
        act(*dialogOrNull);
    });
}

struct ScriptWorkspaceFixture final
{
    StandInProvider Provider;
    QTemporaryDir Project;
    RendererWorkspace Workspace{Provider.GetTooling()};

    ScriptWorkspaceFixture()
    {
        WriteGraphProject(QDir(Project.path()));
        Workspace.SetProject(QFileInfo(Project.path()).canonicalFilePath(), 1);
        Workspace.SetLivePreview(false);
        Workspace.EnterScriptTarget({GraphBindingTarget::World, WORLD_A});
        REQUIRE(Workspace.OpenGraph(Project.filePath(ROOT_PATH)) == true);
        Workspace.resize(1200, 800);
        Workspace.show();
        // No device draws here, so an accepted script is Inactive and a rejected one is a Problem.
        // Every step below works without the Properties panel.
        Find<QWidget>(Workspace, "renderGraphProperties").hide();
        REQUIRE(Workspace.SelectNode(ROOT_FILE, CONFIGURATION, MAP) == true);
        QCoreApplication::processEvents();
    }

    /// Choose one action of the node's canvas context menu.
    void Choose(const QString& action)
    {
        RenderGraphCanvas& canvas = Workspace.GetCanvas();
        QTimer::singleShot(0, &canvas, [action]() {
            QMenu* menuOrNull = qobject_cast<QMenu*>(QApplication::activePopupWidget());
            REQUIRE(menuOrNull != nullptr);
            QAction* actionOrNull = menuOrNull->findChild<QAction*>(action);
            INFO(action.toStdString());
            REQUIRE(actionOrNull != nullptr);
            INFO(actionOrNull->toolTip().toStdString());
            REQUIRE(actionOrNull->isEnabled() == true);
            menuOrNull->close();
            actionOrNull->trigger();
        });
        const QPoint point = canvas.mapFromScene(canvas.GetNodePosition(MAP) + QPointF(20, 10));
        QContextMenuEvent event(QContextMenuEvent::Mouse, point, canvas.viewport()->mapToGlobal(point));
        QApplication::sendEvent(canvas.viewport(), &event);
    }

    /// Fill the open Add dialog with its defaults and accept it.
    static void AcceptAdd(QDialog& inoutDialog)
    {
        QPushButton& accept = Find<QPushButton>(inoutDialog, "renderScriptAccept");
        REQUIRE(QTest::qWaitFor([&accept]() { return accept.isEnabled(); }, CHECK_TIMEOUT_MILLISECONDS) == true);
        CHECK(Find<QComboBox>(inoutDialog, "renderScriptEndpoint").currentText().contains(QStringLiteral("exposure")) ==
              true);
        CHECK(Find<QLineEdit>(inoutDialog, "renderScriptName").text() == DRIVER);
        CHECK(Find<QLabel>(inoutDialog, "renderScriptSummary").text().contains(QStringLiteral("4 bytes")) == true);
        accept.click();
        INFO(Find<QLabel>(inoutDialog, "renderScriptError").text().toStdString());
        REQUIRE(inoutDialog.isVisible() == false);
    }

    void AddFromCanvas()
    {
        Choose(QStringLiteral("renderScriptAddAction"));
    }

    [[nodiscard]] QVector<RenderScriptAttachment> GetScripts()
    {
        QVector<RenderScriptAttachment> scripts;
        QString error;
        REQUIRE(ParseRenderScripts(Workspace.GetDocument().GetScripts(), scripts, error) == true);
        return scripts;
    }
};
} // namespace

TEST_CASE("The canvas adds, runs, edits, saves and undoes a render script with Properties hidden",
          "[editor][render-scripts]")
{
    ScriptWorkspaceFixture fixture;
    RendererWorkspace& workspace = fixture.Workspace;
    RenderScriptController& scripts = workspace.GetRenderScripts();
    const uint64 revision = workspace.GetDocument().GetRevision();
    // The dialog opens after the menu closed, so the handler waits one more turn of the event loop.
    QTimer::singleShot(0, &workspace, [&workspace]() {
        QTimer::singleShot(0, &workspace, [&workspace]() {
            OnNextModal<QDialog>(workspace,
                                 [](QDialog& inoutDialog) { ScriptWorkspaceFixture::AcceptAdd(inoutDialog); });
        });
    });
    fixture.AddFromCanvas();
    REQUIRE(fixture.GetScripts().size() == 1);
    CHECK(fixture.GetScripts().first().Id == DRIVER);
    CHECK(fixture.GetScripts().first().Targets == QVector<GraphBindingScope>{{GraphBindingTarget::World, WORLD_A}});
    CHECK(workspace.GetDocument().GetRevision() == revision + 1);
    CHECK(workspace.IsDirty() == true);
    // The node shows its script, and nothing reached the project folder yet.
    CHECK(workspace.GetCanvas().GetScriptNotes().value(MAP).Label.contains(DRIVER) == true);
    CHECK(QFileInfo::exists(fixture.Project.filePath(GetRenderScriptsFileName())) == false);
    REQUIRE(WaitForState(scripts, DRIVER, RenderScriptState::Inactive) == true);

    // One undo removes the endpoint, the attachment and the callback; redo restores all three.
    workspace.Undo();
    CHECK(fixture.GetScripts().isEmpty() == true);
    CHECK(workspace.IsDirty() == false);
    CHECK(workspace.GetCanvas().GetScriptNotes().isEmpty() == true);
    workspace.Redo();
    REQUIRE(fixture.GetScripts().size() == 1);

    // Editing the body in Scripts changes the live draft only.
    const uint64 added = workspace.GetDocument().GetRevision();
    fixture.Choose(QStringLiteral("renderScriptCodeAction"));
    RenderScriptPanel& panel = Find<RenderScriptPanel>(workspace, "renderScriptsPanel");
    CHECK(Find<QTabWidget>(workspace, "renderGraphViews").currentWidget() == &panel);
    CHECK(panel.GetSelectedScript() == DRIVER);
    CHECK(panel.GetEditor().toPlainText().startsWith(QStringLiteral("--!strict")) == true);
    panel.GetEditor().moveCursor(QTextCursor::End);
    panel.GetEditor().insertPlainText(QStringLiteral("broken\n"));
    REQUIRE(WaitForState(scripts, DRIVER, RenderScriptState::Problem) == true);
    CHECK(workspace.GetDocument().GetRevision() == added);
    CHECK(Find<QLabel>(panel, "renderScriptProblem").text().contains(QStringLiteral("broken line")) == true);
    CHECK(workspace.GetCanvas().GetScriptNotes().value(MAP).IsProblem == true);
    CHECK(panel.GetEditor().GetDiagnosticCount() > 0);

    // The code editor's own undo repairs the body, and leaves the attachment alone.
    Q_EMIT panel.GetEditor().UndoRequested();
    CHECK(fixture.GetScripts().size() == 1);
    REQUIRE(WaitForState(scripts, DRIVER, RenderScriptState::Inactive) == true);
    panel.GetEditor().moveCursor(QTextCursor::End);
    panel.GetEditor().insertPlainText(QStringLiteral("-- tuned\n"));
    REQUIRE(workspace.Save() == true);
    CHECK(workspace.IsDirty() == false);
    CHECK(ReadFixture(fixture.Project.filePath(DRIVER_SOURCE)).endsWith("-- tuned\n") == true);
    CHECK(QFileInfo::exists(fixture.Project.filePath(GetRenderScriptsFileName())) == true);

    // Reopening shows the saved script.
    REQUIRE(workspace.OpenGraph(fixture.Project.filePath(ROOT_PATH)) == true);
    REQUIRE(fixture.GetScripts().size() == 1);
    REQUIRE(WaitForState(scripts, DRIVER, RenderScriptState::Inactive) == true);
    CHECK(panel.GetEditor().toPlainText().endsWith(QStringLiteral("-- tuned\n")) == true);
}

TEST_CASE("Node Details edits the same script; removal confirms and names what changes", "[editor][render-scripts]")
{
    ScriptWorkspaceFixture fixture;
    RendererWorkspace& workspace = fixture.Workspace;
    QTimer::singleShot(0, &workspace, [&workspace]() {
        QTimer::singleShot(0, &workspace, [&workspace]() {
            OnNextModal<QDialog>(workspace, [&workspace](QDialog& inoutDetails) {
                // Add opens over Details.
                OnNextModal<QDialog>(workspace,
                                     [](QDialog& inoutDialog) { ScriptWorkspaceFixture::AcceptAdd(inoutDialog); });
                Find<QPushButton>(inoutDetails, "renderScriptAddForNode").click();
                // The same Details now shows the script's card.
                RenderScriptCard& card = Find<RenderScriptCard>(inoutDetails, "renderScriptCard");
                CHECK(card.GetScript() == DRIVER);
                CHECK(Find<QLabel>(card, "renderScriptFacts").text().contains(WORLD_A) == true);
                CHECK(Find<QLabel>(card, "renderScriptFacts").text().contains(DescribeRenderScriptBuilds(false)) ==
                      true);

                OnNextModal<QDialog>(workspace, [](QDialog& inoutEdit) {
                    QComboBox& builds = Find<QComboBox>(inoutEdit, "renderScriptBuilds");
                    CHECK(builds.currentData().toBool() == false);
                    builds.setCurrentIndex(builds.findData(true));
                    QComboBox& trigger = Find<QComboBox>(inoutEdit, "renderScriptTrigger");
                    trigger.setCurrentIndex(trigger.findData(QStringLiteral("Activated")));
                    REQUIRE(trigger.currentData().toString() == QStringLiteral("Activated"));
                    Find<QPushButton>(inoutEdit, "renderScriptAccept").click();
                    REQUIRE(inoutEdit.isVisible() == false);
                });
                Find<QPushButton>(card, "renderScriptEdit").click();
                inoutDetails.accept();
            });
        });
    });
    fixture.Choose(DETAILS_ACTION);
    REQUIRE(fixture.GetScripts().size() == 1);
    CHECK(GetRenderScriptIdentity(fixture.GetScripts().first()).Trigger.endsWith(QStringLiteral("Activated")) == true);
    CHECK(fixture.GetScripts().first().IsDevelopment == true);
    CHECK(workspace.GetDocument().GetScripts().Metadata.contains("\"purpose\":\"Development\"") == true);

    const uint64 revision = workspace.GetDocument().GetRevision();
    const auto remove = [&fixture, &workspace](bool isConfirmed) {
        QTimer::singleShot(0, &workspace, [&workspace, isConfirmed]() {
            QTimer::singleShot(0, &workspace, [&workspace, isConfirmed]() {
                OnNextModal<QMessageBox>(workspace, [isConfirmed](QMessageBox& inoutBox) {
                    CHECK(inoutBox.objectName() == QStringLiteral("renderScriptRemoval"));
                    CHECK(inoutBox.text().contains(DRIVER) == true);
                    CHECK(inoutBox.defaultButton() == inoutBox.button(QMessageBox::Cancel));
                    isConfirmed == true ? Find<QPushButton>(inoutBox, "renderScriptConfirmRemoval").click()
                                        : inoutBox.button(QMessageBox::Cancel)->click();
                });
            });
        });
        fixture.Choose(QStringLiteral("renderScriptRemoveAction"));
    };
    remove(false);
    CHECK(workspace.GetDocument().GetRevision() == revision);
    REQUIRE(fixture.GetScripts().size() == 1);
    remove(true);
    CHECK(fixture.GetScripts().isEmpty() == true);
    workspace.Undo();
    CHECK(fixture.GetScripts().size() == 1);
}

TEST_CASE("Removing a scripted node keeps the script and offers Rebind; a rename follows", "[editor][render-scripts]")
{
    ScriptWorkspaceFixture fixture;
    RendererWorkspace& workspace = fixture.Workspace;
    RenderScriptController& scripts = workspace.GetRenderScripts();
    QTimer::singleShot(0, &workspace, [&workspace]() {
        QTimer::singleShot(0, &workspace, [&workspace]() {
            OnNextModal<QDialog>(workspace,
                                 [](QDialog& inoutDialog) { ScriptWorkspaceFixture::AcceptAdd(inoutDialog); });
        });
    });
    fixture.AddFromCanvas();
    REQUIRE(WaitForState(scripts, DRIVER, RenderScriptState::Inactive) == true);
    const RenderScriptIdentity identity = GetRenderScriptIdentity(fixture.GetScripts().first());

    // Removing the producer keeps the accepted attachment, names the problem and points to its repair.
    REQUIRE(workspace.SelectNode(ROOT_FILE, CONFIGURATION, MAP) == true);
    workspace.RemoveSelectedNodes();
    // First the graph itself needs a repair: its Export lost the only wire.
    REQUIRE(QTest::qWaitFor([&scripts]() { return scripts.GetProblem().isEmpty() == false; },
                            CHECK_TIMEOUT_MILLISECONDS) == true);
    REQUIRE(fixture.GetScripts().size() == 1);
    REQUIRE(workspace.GetDocument().Connect(ROOT_FILE,
                                            CONFIGURATION,
                                            QStringLiteral("draw.color"),
                                            QStringLiteral("result.texture")) == RenderGraphDocumentStatus::Ok);
    scripts.Refresh();
    REQUIRE(WaitForState(scripts, DRIVER, RenderScriptState::Problem) == true);
    CHECK(scripts.GetProblem().isEmpty() == true);
    const RenderScriptRow row = FindRow(scripts, DRIVER);
    CHECK(row.Report.Message.isEmpty() == false);
    REQUIRE(fixture.GetScripts().size() == 1);
    CHECK(GetRenderScriptIdentity(fixture.GetScripts().first()).Endpoints == identity.Endpoints);
    workspace.ShowScriptsView(DRIVER);
    RenderScriptPanel& panel = Find<RenderScriptPanel>(workspace, "renderScriptsPanel");
    CHECK(Find<QLabel>(panel, "renderScriptProblem").isHidden() == false);
    workspace.Undo();
    workspace.Undo();
    REQUIRE(WaitForState(scripts, DRIVER, RenderScriptState::Inactive) == true);
    // The same line now only says why the accepted script is not running.
    CHECK(Find<QLabel>(panel, "renderScriptProblem").text().contains(QStringLiteral("Live Preview")) == true);

    // Disabling the node says so instead of reporting a missing endpoint.
    REQUIRE(workspace.GetDocument().ToggleNodeEnabled(ROOT_FILE, CONFIGURATION, MAP) == RenderGraphDocumentStatus::Ok);
    scripts.Refresh();
    REQUIRE(WaitForState(scripts, DRIVER, RenderScriptState::Problem) == true);
    CHECK(FindRow(scripts, DRIVER).Report.Message.contains(QStringLiteral("is disabled")) == true);
    workspace.Undo();
    REQUIRE(WaitForState(scripts, DRIVER, RenderScriptState::Inactive) == true);

    // Renaming the producer on the canvas moves the endpoint and the attachment in the same undo step.
    const QString renamed = QStringLiteral("display");
    const uint64 revision = workspace.GetDocument().GetRevision();
    QTimer::singleShot(0, &workspace, [&workspace, renamed]() {
        QTimer::singleShot(0, &workspace, [&workspace, renamed]() {
            OnNextModal<QDialog>(workspace, [renamed](QDialog& inoutDialog) {
                Find<QLineEdit>(inoutDialog, "renderGraphNodeName").setText(renamed);
                Find<QPushButton>(inoutDialog, "renderGraphRenameNode").click();
                CHECK(inoutDialog.isVisible() == false);
            });
        });
    });
    fixture.Choose(QStringLiteral("renderGraphRenameNodeAction"));
    CHECK(workspace.GetDocument().GetRevision() == revision + 1);
    const auto getProducer = [&fixture]() {
        return fixture.GetScripts().first().Ports.first().toObject().value(QStringLiteral("producer")).toString();
    };
    CHECK(getProducer() == QStringLiteral("Main/display"));
    CHECK(GetRenderScriptIdentity(fixture.GetScripts().first()).Endpoints == identity.Endpoints);
    REQUIRE(WaitForState(scripts, DRIVER, RenderScriptState::Inactive) == true);
    workspace.Undo();
    CHECK(getProducer() == QStringLiteral("Main/map"));

    // A rename made outside the canvas leaves the endpoint behind; Rebind repairs it and keeps every ID.
    QByteArray text = workspace.GetDocument().GetDraft(ROOT_FILE);
    text.replace("\"id\": \"map\"", "\"id\": \"display\"");
    text.replace("\"map.color\"", "\"display.color\"");
    REQUIRE(workspace.GetDocument().SetText(ROOT_FILE, text) == RenderGraphDocumentStatus::Ok);
    scripts.Refresh();
    REQUIRE(WaitForState(scripts, DRIVER, RenderScriptState::Problem) == true);
    CHECK(FindRow(scripts, DRIVER).Action == QStringLiteral("Rebind"));
    QPushButton& repair = Find<QPushButton>(panel, "renderScriptRepair");
    REQUIRE(QTest::qWaitFor([&repair]() { return repair.isHidden() == false; }, CHECK_TIMEOUT_MILLISECONDS) == true);
    OnNextModal<QDialog>(workspace, [](QDialog& inoutDialog) {
        QPushButton& accept = Find<QPushButton>(inoutDialog, "renderScriptAccept");
        REQUIRE(QTest::qWaitFor([&accept]() { return accept.isEnabled(); }, CHECK_TIMEOUT_MILLISECONDS) == true);
        CHECK(Find<QComboBox>(inoutDialog, "renderScriptEndpoint").currentText().contains(QStringLiteral("display")) ==
              true);
        accept.click();
        INFO(Find<QLabel>(inoutDialog, "renderScriptError").text().toStdString());
        REQUIRE(inoutDialog.isVisible() == false);
    });
    repair.click();
    CHECK(getProducer() == QStringLiteral("Main/display"));
    CHECK(GetRenderScriptIdentity(fixture.GetScripts().first()).Endpoints == identity.Endpoints);
    REQUIRE(WaitForState(scripts, DRIVER, RenderScriptState::Inactive) == true);
}

TEST_CASE("The endpoint picker explains missing prerequisites where the author asked", "[editor][render-scripts]")
{
    ScriptWorkspaceFixture fixture;
    RendererWorkspace& workspace = fixture.Workspace;
    // Without an open World there is no target to limit the script to, but every eligible one can be chosen.
    workspace.EnterScriptTarget({});
    QTimer::singleShot(0, &workspace, [&workspace]() {
        QTimer::singleShot(0, &workspace, [&workspace]() {
            OnNextModal<QDialog>(workspace, [](QDialog& inoutDialog) {
                QPushButton& accept = Find<QPushButton>(inoutDialog, "renderScriptAccept");
                REQUIRE(QTest::qWaitFor([&accept]() { return accept.isEnabled(); }, CHECK_TIMEOUT_MILLISECONDS) ==
                        true);
                QComboBox& implementation = Find<QComboBox>(inoutDialog, "renderScriptImplementation");
                implementation.setCurrentIndex(implementation.findData(QStringLiteral("native")));
                CHECK(accept.isEnabled() == false);
                CHECK(Find<QLabel>(inoutDialog, "renderScriptSetup").isHidden() == false);
                CHECK(Find<QPushButton>(inoutDialog, "renderScriptCopyStub").isHidden() == false);
                implementation.setCurrentIndex(0);
                CHECK(accept.isEnabled() == true);
                // A bad name is explained inside the dialog, which stays open with the draft.
                QLineEdit& name = Find<QLineEdit>(inoutDialog, "renderScriptName");
                name.clear();
                accept.click();
                CHECK(inoutDialog.isVisible() == true);
                CHECK(Find<QLabel>(inoutDialog, "renderScriptError").isHidden() == false);
                name.setText(QStringLiteral("everywhere"));
                accept.click();
                CHECK(inoutDialog.isVisible() == false);
            });
        });
    });
    fixture.AddFromCanvas();
    REQUIRE(fixture.GetScripts().size() == 1);
    CHECK(fixture.GetScripts().first().IsForAllTargets == true);
}
#endif
} // namespace ludus::editor
