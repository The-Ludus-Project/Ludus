// Authoring variables and events in the Rendering workspace (RV3, issue 3919): the canvas with Properties hidden, the
// Variables view, World fields, the keyboard and dragging share one undoable operation each.
#include "internal/code_editor.h"
#include "internal/render_graph_canvas.h"
#include "internal/render_logic_actions.h"
#include "internal/render_logic_panel.h"
#include "internal/renderer_workspace.h"
#include "render_script_fixture.h"

#include <QAction>
#include <QApplication>
#include <QComboBox>
#include <QContextMenuEvent>
#include <QDialog>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QInputMethodEvent>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QMessageBox>
#include <QMimeData>
#include <QPushButton>
#include <QTabBar>
#include <QTabWidget>
#include <QTimer>

namespace ludus::editor
{
#if defined(Q_OS_UNIX)
namespace
{
using namespace render_script_tests;
using namespace foundation;
const QString MAP = QStringLiteral("map");
const QString CONFIGURATION = QStringLiteral("Default");
const QString SUN = QStringLiteral("sun");
constexpr int32 NARROW_WIDTH = 420;
constexpr int32 WIDE_WIDTH = 1200;
constexpr int32 HEIGHT = 700;

template <typename Widget>
Widget& Find(QWidget& inoutParent, const char* name)
{
    Widget* foundOrNull = inoutParent.findChild<Widget*>(QString::fromLatin1(name));
    INFO(name);
    REQUIRE(foundOrNull != nullptr);
    return *foundOrNull;
}

/// Run act on the next modal of a type once it is open.
template <typename Dialog, typename Act>
void OnNextModal(QObject& inoutContext, Act act)
{
    QTimer* timer = new QTimer(&inoutContext);
    QObject::connect(timer, &QTimer::timeout, &inoutContext, [timer, act]() {
        Dialog* dialogOrNull = qobject_cast<Dialog*>(QApplication::activeModalWidget());
        if (dialogOrNull != nullptr)
        {
            timer->stop();
            timer->deleteLater();
            act(*dialogOrNull);
        }
    });
    timer->start(1);
}

void Accept(QDialog& inoutDialog, const char* error)
{
    QPushButton& accept = Find<QPushButton>(inoutDialog, "renderLogicAccept");
    REQUIRE(QTest::qWaitFor([&accept]() { return accept.isEnabled(); }, CHECK_TIMEOUT_MILLISECONDS) == true);
    accept.click();
    INFO(Find<QLabel>(inoutDialog, error).text().toStdString());
    REQUIRE(inoutDialog.isVisible() == false);
}

struct LogicWorkspaceFixture final
{
    StandInProvider Provider;
    QTemporaryDir Project;
    RendererWorkspace Workspace{Provider.GetTooling()};

    LogicWorkspaceFixture()
    {
        WriteGraphProject(QDir(Project.path()));
        Workspace.SetProject(QFileInfo(Project.path()).canonicalFilePath(), 1);
        Workspace.SetLivePreview(false);
        Workspace.EnterScriptTarget({GraphBindingTarget::World, WORLD_A});
        REQUIRE(Workspace.OpenGraph(Project.filePath(ROOT_PATH)) == true);
        const QJsonObject sun{
            {QStringLiteral("id"), SUN},
            {QStringLiteral("name"), QStringLiteral("Sun")},
            {QStringLiteral("components"),
             QJsonObject{{QStringLiteral("light"), QJsonObject{{QStringLiteral("intensity"), 2}}}}},
        };
        Workspace.SetScriptWorld({{QStringLiteral("version"), 1}, {QStringLiteral("entities"), QJsonArray{sun}}});
        Workspace.resize(WIDE_WIDTH, HEIGHT);
        Workspace.show();
        Find<QWidget>(Workspace, "renderGraphProperties").hide();
        REQUIRE(Workspace.SelectNode(ROOT_FILE, CONFIGURATION, MAP) == true);
        Workspace.GetRenderScripts().RequestCandidates();
        REQUIRE(QTest::qWaitFor([this]() { return Workspace.GetRenderScripts().HasCandidates(); },
                                CHECK_TIMEOUT_MILLISECONDS) == true);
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
            REQUIRE(actionOrNull->isEnabled() == true);
            menuOrNull->close();
            actionOrNull->trigger();
        });
        const QPoint point = canvas.mapFromScene(canvas.GetNodePosition(MAP) + QPointF(20, 10));
        QContextMenuEvent event(QContextMenuEvent::Mouse, point, canvas.viewport()->mapToGlobal(point));
        QApplication::sendEvent(canvas.viewport(), &event);
    }
    [[nodiscard]] QVector<RenderVariable> GetVariables()
    {
        QVector<RenderVariable> variables;
        QVector<RenderEvent> events;
        QString error;
        REQUIRE(Workspace.GetRenderLogicActions().ReadDraft(variables, events, error) == true);
        return variables;
    }
    [[nodiscard]] QVector<RenderEvent> GetEvents()
    {
        QVector<RenderVariable> variables;
        QVector<RenderEvent> events;
        QString error;
        REQUIRE(Workspace.GetRenderLogicActions().ReadDraft(variables, events, error) == true);
        return events;
    }
    /// Supply the exposure from a new variable, from the canvas.
    void SupplyExposure()
    {
        OnNextModal<QDialog>(Workspace, [](QDialog& inoutDialog) {
            CHECK(Find<QComboBox>(inoutDialog, "renderEventOperation").currentData().toString() ==
                  QStringLiteral("Supply"));
            CHECK(Find<QComboBox>(inoutDialog, "renderEventInput").currentText() ==
                  QStringLiteral("Main/map.exposure"));
            CHECK(Find<QLabel>(inoutDialog, "renderEventNewScopeText").text().isEmpty() == false);
            Accept(inoutDialog, "renderEventError");
        });
        Choose(QStringLiteral("renderLogicBind:exposure"));
        REQUIRE(GetEvents().size() == 1);
        REQUIRE(GetVariables().size() == 1);
    }
    [[nodiscard]] RenderLogicPanel& GetPanel()
    {
        return Find<RenderLogicPanel>(Workspace, "renderLogicPanel");
    }
    /// Type a name as a host input method does and accept the New Variable form.
    void AddVariable(const QString& name)
    {
        OnNextModal<QDialog>(Workspace, [name](QDialog& inoutDialog) {
            QLineEdit& edit = Find<QLineEdit>(inoutDialog, "renderVariableName");
            REQUIRE(edit.testAttribute(Qt::WA_InputMethodEnabled) == true);
            QInputMethodEvent composing(name.left(1), {});
            QApplication::sendEvent(&edit, &composing);
            CHECK(edit.text().isEmpty() == true);
            QInputMethodEvent committed;
            committed.setCommitString(name);
            QApplication::sendEvent(&edit, &committed);
            CHECK(edit.text() == name);
            Accept(inoutDialog, "renderVariableError");
        });
        Find<QPushButton>(GetPanel(), "renderLogicNewVariable").click();
    }
    static void Drop(QWidget& inoutViewport, QPoint position, const QString& format, const QString& id)
    {
        QMimeData data;
        data.setData(format, id.toUtf8());
        // Qt delivers a drop to the widget that accepted the drag when it entered.
#    if QT_VERSION >= QT_VERSION_CHECK(6, 12, 0)
        // Qt 6.12 deprecates the integer position, which is the only form in older Linux and Windows kits.
        QDragEnterEvent enter(QPointF(position), Qt::CopyAction, &data, Qt::LeftButton, Qt::NoModifier);
#    else
        QDragEnterEvent enter(position, Qt::CopyAction, &data, Qt::LeftButton, Qt::NoModifier);
#    endif
        QApplication::sendEvent(&inoutViewport, &enter);
        CHECK(enter.isAccepted() == true);
        QDropEvent drop(QPointF(position), Qt::CopyAction, &data, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(&inoutViewport, &drop);
        CHECK(drop.isAccepted() == true);
    }
};
} // namespace

TEST_CASE("The canvas supplies a node from a variable without code, with Properties hidden", "[editor][render-logic]")
{
    LogicWorkspaceFixture fixture;
    RendererWorkspace& workspace = fixture.Workspace;
    const uint64 revision = workspace.GetDocument().GetRevision();
    fixture.SupplyExposure();
    // One edit declares the variable, the endpoint and the event, and shows the event.
    CHECK(workspace.GetDocument().GetRevision() == revision + 1);
    CHECK(fixture.GetVariables().first().Default.toDouble() == 1.0);
    RenderLogicPanel& panel = fixture.GetPanel();
    CHECK(Find<QTabWidget>(workspace, "renderGraphViews").currentWidget() == &panel);
    CHECK(panel.IsEventSelected() == true);
    CHECK(panel.GetSelected() == fixture.GetEvents().first().Attachment.Id);
    CHECK(workspace.GetCanvas().GetScriptNotes().contains(MAP) == true);
    CHECK(Find<QLabel>(panel, "renderLogicFacts").text().contains(QStringLiteral("Input 1")) == true);
    CHECK(QFileInfo::exists(fixture.Project.filePath(GetRenderScriptsFileName())) == false);

    workspace.Undo();
    CHECK(fixture.GetEvents().isEmpty() == true);
    CHECK(fixture.GetVariables().isEmpty() == true);
    CHECK(workspace.IsDirty() == false);
    workspace.Redo();
    REQUIRE(fixture.GetEvents().size() == 1);

    REQUIRE(workspace.Save() == true);
    const QString source = fixture.GetEvents().first().Attachment.Source;
    CHECK(ReadFixture(fixture.Project.filePath(source)).contains("event.Inputs[1]") == true);
    REQUIRE(workspace.OpenGraph(fixture.Project.filePath(ROOT_PATH)) == true);
    CHECK(fixture.GetEvents().size() == 1);
    CHECK(fixture.GetVariables().size() == 1);
    CHECK(workspace.IsDirty() == false);
}

TEST_CASE("Variables are named, connected, disconnected and removed from the keyboard", "[editor][render-logic]")
{
    LogicWorkspaceFixture fixture;
    fixture.SupplyExposure();
    const QString exposure = fixture.GetVariables().first().Id;
    const QString supply = fixture.GetEvents().first().Attachment.Id;
    // A name outside ASCII comes through the host input method; its ID stays portable.
    fixture.AddVariable(QStringLiteral("노출"));
    REQUIRE(fixture.GetVariables().size() == 2);
    RenderLogicPanel& panel = fixture.GetPanel();
    const QString added = panel.GetSelected();
    CHECK(added != exposure);
    CHECK(panel.IsEventSelected() == false);
    CHECK(Find<QLabel>(panel, "renderLogicTitle").text().contains(QStringLiteral("노출")) == true);

    RenderLogicTree& variables = Find<RenderLogicTree>(panel, "renderVariables");
    // F2 renames in the same form; the ID and its connections stay.
    OnNextModal<QDialog>(fixture.Workspace, [](QDialog& inoutDialog) {
        QLineEdit& name = Find<QLineEdit>(inoutDialog, "renderVariableName");
        CHECK(name.selectedText() == name.text());
        name.setText(QStringLiteral("Artist gain"));
        Accept(inoutDialog, "renderVariableError");
    });
    QTest::keyClick(&variables, Qt::Key_F2);
    CHECK(panel.GetSelected() == added);
    CHECK(Find<QLabel>(panel, "renderLogicTitle").text().contains(QStringLiteral("Artist gain")) == true);

    // The menu connects without a pointer; the callback's input numbers follow, and Undo restores them.
    QMenu connections;
    fixture.Workspace.GetRenderLogicActions().AddConnectionMenu(connections, panel, supply, true);
    QMenu* choicesOrNull =
        connections.findChild<QMenu*>(QStringLiteral("renderLogicConnect:%1:%2").arg(supply, exposure));
    REQUIRE(choicesOrNull != nullptr);
    REQUIRE(choicesOrNull->actions().size() == 4);
    CHECK(choicesOrNull->actions().first()->isChecked() == true);

    // Delete asks first, names what changes, and one Undo restores everything.
    variables.Select(exposure);
    OnNextModal<QMessageBox>(fixture.Workspace, [&supply](QMessageBox& inoutBox) {
        CHECK(inoutBox.objectName() == QStringLiteral("renderVariableRemoval"));
        CHECK(inoutBox.text().contains(supply) == true);
        CHECK(inoutBox.defaultButton() == inoutBox.button(QMessageBox::Cancel));
        inoutBox.reject();
    });
    QTest::keyClick(&variables, Qt::Key_Delete);
    CHECK(fixture.GetVariables().size() == 2);
    OnNextModal<QMessageBox>(fixture.Workspace, [](QMessageBox& inoutBox) {
        for (QAbstractButton* button : inoutBox.buttons())
        {
            if (button != inoutBox.button(QMessageBox::Cancel))
            {
                button->click();
                return;
            }
        }
    });
    QTest::keyClick(&variables, Qt::Key_Delete);
    CHECK(fixture.GetVariables().size() == 1);
    // Without a variable the event is a plain graph script, so Scripts lists it.
    CHECK(fixture.GetEvents().isEmpty() == true);
    fixture.Workspace.Undo();
    CHECK(fixture.GetVariables().size() == 2);
    CHECK(fixture.GetEvents().first().Bindings.size() == 1);
}

TEST_CASE("Dragging reads, writes and supplies like the menus", "[editor][render-logic]")
{
    LogicWorkspaceFixture fixture;
    fixture.SupplyExposure();
    const QString exposure = fixture.GetVariables().first().Id;
    fixture.AddVariable(QStringLiteral("Gain"));
    fixture.AddVariable(QStringLiteral("Bias"));
    RenderLogicActions& actions = fixture.Workspace.GetRenderLogicActions();
    // Exposure = Gain, computed by a new event that starts with the selected variable.
    OnNextModal<QDialog>(fixture.Workspace, [&exposure](QDialog& inoutDialog) {
        QComboBox& output = Find<QComboBox>(inoutDialog, "renderEventOutput");
        output.setCurrentIndex(output.findData(exposure));
        Find<QLineEdit>(inoutDialog, "renderEventName").setText(QStringLiteral("combine"));
        Accept(inoutDialog, "renderEventError");
    });
    RenderEventPreset preset;
    preset.Reads = {QStringLiteral("Gain")};
    actions.AddEvent(fixture.Workspace, preset);
    REQUIRE(fixture.GetEvents().size() == 2);

    // A variable dropped on an event is read by it.
    RenderLogicPanel& panel = fixture.GetPanel();
    RenderLogicTree& events = Find<RenderLogicTree>(panel, "renderEvents");
    RenderLogicTree& variables = Find<RenderLogicTree>(panel, "renderVariables");
    events.Select(QStringLiteral("combine"));
    QCoreApplication::processEvents();
    LogicWorkspaceFixture::Drop(*events.viewport(),
                                events.visualItemRect(events.currentItem()).center(),
                                GetRenderVariableMimeType(),
                                QStringLiteral("Bias"));
    const auto getReads = [&fixture]() {
        for (const RenderEvent& event : fixture.GetEvents())
        {
            if (event.Attachment.Id == QStringLiteral("combine"))
            {
                return event.GetVariables(RenderVariableAccess::Read);
            }
        }
        return QStringList();
    };
    CHECK(getReads() == QStringList{QStringLiteral("Bias"), QStringLiteral("Gain")});

    // An event dropped on a variable that another event writes asks before it takes over.
    variables.Select(exposure);
    QCoreApplication::processEvents();
    OnNextModal<QMessageBox>(fixture.Workspace, [](QMessageBox& inoutBox) {
        CHECK(inoutBox.objectName() == QStringLiteral("renderVariableWriter"));
        inoutBox.reject();
    });
    actions.Connect(panel, exposure, fixture.GetEvents().first().Attachment.Id, RenderVariableAccess::Write);
    // Catalog operations refuse a connection their shape has no place for, where the author acted.
    CHECK(fixture.GetVariables().size() == 3);

    // A variable dropped on a canvas node supplies it: this input already has a source, so the form stays open and says
    // so.
    RenderGraphCanvas& canvas = fixture.Workspace.GetCanvas();
    fixture.Workspace.UseVariableOnNode(QStringLiteral("Gain"), QStringLiteral("scene"));
    CHECK(Find<QLabel>(panel, "renderLogicStatus").text().contains(QStringLiteral("scene")) == true);
    Find<QTabWidget>(fixture.Workspace, "renderGraphViews").setCurrentWidget(&canvas);
    bool hasOpened = false;
    OnNextModal<QDialog>(fixture.Workspace, [&hasOpened](QDialog& inoutDialog) {
        hasOpened = true;
        CHECK(Find<QComboBox>(inoutDialog, "renderEventSupplied").currentData().toString() == QStringLiteral("Gain"));
        Find<QPushButton>(inoutDialog, "renderLogicAccept").click();
        CHECK(inoutDialog.isVisible() == true);
        CHECK(Find<QLabel>(inoutDialog, "renderEventError").text().contains(QStringLiteral("already supplies")) ==
              true);
        inoutDialog.reject();
    });
    LogicWorkspaceFixture::Drop(*canvas.viewport(),
                                canvas.mapFromScene(canvas.GetNodePosition(MAP) + QPointF(20, 10)),
                                GetRenderVariableMimeType(),
                                QStringLiteral("Gain"));
    REQUIRE(QTest::qWaitFor([&hasOpened]() { return hasOpened; }, CHECK_TIMEOUT_MILLISECONDS) == true);
}

TEST_CASE("A result offers only the triggers its graph can reach", "[editor][render-logic]")
{
    LogicWorkspaceFixture fixture;
    // The fixture graph exports an image but accumulates nothing.
    const RenderScriptCandidate* resultOrNull = nullptr;
    for (const RenderScriptCandidate& candidate : fixture.Workspace.GetRenderScripts().GetCandidates())
    {
        resultOrNull = candidate.Kind == QStringLiteral("Export") ? &candidate : resultOrNull;
    }
    REQUIRE(resultOrNull != nullptr);
    REQUIRE(resultOrNull->Cadences.contains(QStringLiteral("AfterAccumulation")) == false);
    RenderEventPreset preset;
    preset.Producer = resultOrNull->Producer;
    preset.Port = resultOrNull->Port;
    preset.Operation = QStringLiteral("Sum");
    OnNextModal<QDialog>(fixture.Workspace, [](QDialog& inoutDialog) {
        const QComboBox& trigger = Find<QComboBox>(inoutDialog, "renderEventTrigger");
        CHECK(trigger.currentData().toString() == QStringLiteral("EveryRender"));
        CHECK(trigger.findData(QStringLiteral("AfterAccumulation")) == -1);
        CHECK(trigger.findData(QStringLiteral("OnDemand")) != -1);
        inoutDialog.reject();
    });
    fixture.Workspace.GetRenderLogicActions().AddEvent(fixture.Workspace, preset);
}

TEST_CASE("A World field becomes a variable that keeps following it", "[editor][render-logic]")
{
    LogicWorkspaceFixture fixture;
    OnNextModal<QDialog>(fixture.Workspace, [](QDialog& inoutDialog) {
        CHECK(Find<QComboBox>(inoutDialog, "renderVariableField").currentText().contains(QStringLiteral("Sun")) ==
              true);
        CHECK(Find<QLineEdit>(inoutDialog, "renderVariableDefault").text() == QStringLiteral("2"));
        Accept(inoutDialog, "renderVariableError");
    });
    CHECK(fixture.Workspace
              .CreateVariableFromField(fixture.Workspace, SUN, QStringLiteral("light"), QStringLiteral("intensity"))
              .isEmpty() == true);
    REQUIRE(fixture.GetVariables().size() == 1);
    const RenderVariable variable = fixture.GetVariables().first();
    CHECK(variable.Field.Entity == SUN);
    CHECK(variable.Field.Field == QStringLiteral("intensity"));
    CHECK(variable.Name == QStringLiteral("Sun intensity"));
    CHECK(Find<QLabel>(fixture.GetPanel(), "renderLogicFacts").text().contains(QStringLiteral("Sun")) == true);
}

TEST_CASE("A narrow Variables view keeps the selection and every command", "[editor][render-logic]")
{
    LogicWorkspaceFixture fixture;
    fixture.SupplyExposure();
    RenderLogicPanel panel(fixture.Workspace.GetRenderLogicActions());
    panel.resize(WIDE_WIDTH, HEIGHT);
    panel.show();
    QTabBar& pages = Find<QTabBar>(panel, "renderLogicPages");
    CHECK(pages.isVisible() == false);
    const QString event = fixture.GetEvents().first().Attachment.Id;
    panel.Show(event, true);
    panel.resize(NARROW_WIDTH, HEIGHT);
    QCoreApplication::processEvents();
    CHECK(panel.width() == NARROW_WIDTH);
    REQUIRE(pages.isVisible() == true);
    CHECK(Find<RenderLogicTree>(panel, "renderEvents").isVisible() == true);
    CHECK(Find<RenderLogicTree>(panel, "renderVariables").isVisible() == false);
    CHECK(Find<RenderLogicTree>(panel, "renderEvents").GetSelected() == event);
    pages.setCurrentIndex(2);
    CHECK(Find<QLabel>(panel, "renderLogicTitle").isVisible() == true);
    CHECK(Find<QLabel>(panel, "renderLogicTitle").text() == event);
    CHECK(Find<RenderLogicTree>(panel, "renderEvents").isVisible() == false);
    panel.resize(WIDE_WIDTH, HEIGHT);
    QCoreApplication::processEvents();
    CHECK(pages.isVisible() == false);
    CHECK(Find<RenderLogicTree>(panel, "renderVariables").isVisible() == true);
    CHECK(panel.GetSelected() == event);
}
#endif
} // namespace ludus::editor
