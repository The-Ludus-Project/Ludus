// Rendering workspace RW2 through the production workspace: canvas stage actions on the nested trace
// pass of the shipped visibility and secondary rays template, keyboard Details and Subgraph entry,
// local failure reports, pins, shader Back/Forward and Shader Explorer with the canvas hidden.
#include "internal/code_document_tab.h"
#include "internal/code_editor.h"
#include "internal/code_editor_area.h"
#include "internal/render_graph_canvas.h"
#include "internal/render_graph_document.h"
#include "internal/render_graph_shader_assistance.h"
#include "internal/render_graph_shader_explorer.h"
#include "internal/render_graph_shader_explorer_window.h"
#include "internal/render_graph_shader_navigation.h"
#include "internal/render_graph_shader_usages.h"
#include "internal/render_graph_shader_usages_window.h"
#include "internal/render_graph_stage_bar.h"
#include "internal/renderer_workspace.h"

#include <ludus/foundation/base/types.h>

#include <catch2/catch_test_macros.hpp>

#include <functional>

#include <QAbstractButton>
#include <QAction>
#include <QApplication>
#include <QClipboard>
#include <QComboBox>
#include <QContextMenuEvent>
#include <QCoreApplication>
#include <QDialog>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QLineF>
#include <QMenu>
#include <QMessageBox>
#include <QPoint>
#include <QPushButton>
#include <QRect>
#include <QString>
#include <QTableWidget>
#include <QTemporaryDir>
#include <QTest>
#include <QTextBlock>
#include <QTextCursor>
#include <QTimer>
#include <QToolButton>
#include <QTreeWidget>
#include <QTreeWidgetItemIterator>

using namespace ludus::editor;
using namespace ludus::foundation;
namespace
{
constexpr QLatin1StringView ROOT_GRAPH{"main.lurender.json"};
constexpr QLatin1StringView LIBRARY{"library.lurender.json"};
constexpr QLatin1StringView LIBRARY_CONFIGURATION{"VisibilitySecondaryRays"};
constexpr QLatin1StringView DEFAULT{"Default"};
constexpr QLatin1StringView TRACE{"trace"};
constexpr QLatin1StringView GENERATE{"main_shaders/generate.lusl"};
constexpr QLatin1StringView MISS{"main_shaders/miss.lusl"};
constexpr QLatin1StringView MANIFEST{"main.lushader.json"};

QByteArray ReadFile(const QString& path)
{
    QFile file(path);
    REQUIRE(file.open(QIODevice::ReadOnly) == true);
    return file.readAll();
}

void WriteFile(const QString& path, const QByteArray& bytes)
{
    REQUIRE(QDir().mkpath(QFileInfo(path).absolutePath()) == true);
    QFile file(path);
    REQUIRE(file.open(QIODevice::WriteOnly | QIODevice::Truncate) == true);
    REQUIRE(file.write(bytes) == bytes.size());
}

/// The shipped visibility and secondary rays package under project/graphs/Main, with a second
/// instance `transport2` of its transport library beside `transport`.
QString MakePackage(const QTemporaryDir& project)
{
    const QDir source(
        QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT "/modules/graphics/renderer/render_graphs/visibility_secondary_rays"));
    const QString package = QDir(project.path()).filePath(QStringLiteral("graphs/Main"));
    for (const QString& file : {QString(LIBRARY),
                                QStringLiteral("main_shaders/closest.lusl"),
                                QStringLiteral("main_shaders/color.lusl"),
                                QStringLiteral("main_shaders/depth.lusl"),
                                QString(GENERATE),
                                QStringLiteral("main_shaders/geometry.lusl"),
                                QString(MISS)})
    {
        WriteFile(QDir(package).filePath(file), ReadFile(source.filePath(file)));
    }
    QByteArray manifest = ReadFile(source.filePath(QStringLiteral("main.lushader.json.in")));
    manifest.replace("@LUDUS_DEFAULT_RENDER_GRAPH_PROFILES@", "[\"metal\"]");
    WriteFile(QDir(package).filePath(MANIFEST), manifest);
    QJsonObject root = QJsonDocument::fromJson(ReadFile(source.filePath(ROOT_GRAPH))).object();
    QJsonArray configurations = root.value(QStringLiteral("configurations")).toArray();
    QJsonObject configuration = configurations.at(0).toObject();
    QJsonArray nodes = configuration.value(QStringLiteral("nodes")).toArray();
    nodes.append(QJsonObject{{QStringLiteral("id"), QStringLiteral("transport2")},
                             {QStringLiteral("kind"), QStringLiteral("Subgraph")},
                             {QStringLiteral("asset"), LIBRARY},
                             {QStringLiteral("configuration"), LIBRARY_CONFIGURATION}});
    configuration.insert(QStringLiteral("nodes"), nodes);
    configurations.replace(0, configuration);
    root.insert(QStringLiteral("configurations"), configurations);
    WriteFile(QDir(package).filePath(ROOT_GRAPH), QJsonDocument(root).toJson());
    return package;
}

/// Select `node` on the canvas as a pointer or keyboard gesture does.
void SelectOnCanvas(RenderGraphCanvas& inoutCanvas, const QString& node)
{
    inoutCanvas.SelectNode(node);
    Q_EMIT inoutCanvas.NodesSelected(node.isEmpty() == true ? QStringList{} : QStringList{node});
}

/// Enter Subgraph `instance` of the root Default configuration on the canvas.
void EnterInstance(RenderGraphCanvas& inoutCanvas, const QString& instance)
{
    if (inoutCanvas.GetFile() != ROOT_GRAPH)
    {
        REQUIRE(inoutCanvas.GetHistory().VisitAncestor(0) == true);
    }
    REQUIRE(inoutCanvas.GetFile() == ROOT_GRAPH);
    REQUIRE(inoutCanvas.ActivateNode(instance) == true);
    REQUIRE(inoutCanvas.GetFile() == LIBRARY);
    REQUIRE(inoutCanvas.GetHistory().GetPath().constLast().Instance == instance);
}

/// Open Details on `node` as a double-click or Return does, and add a compute stage there. `duringEdit` runs
/// while the dialog is open, before the edit. Returns whether Details opened.
[[nodiscard]] bool
AddStageInDetails(RendererWorkspace& inoutWorkspace, const QString& node, const std::function<void()>& duringEdit = {})
{
    bool hasOpened = false;
    // Owns the queued step, so a request that opens no dialog leaves nothing behind for a later event loop.
    QObject scope;
    QTimer::singleShot(0, &scope, [&]() {
        QDialog* detailsOrNull = qobject_cast<QDialog*>(QApplication::activeModalWidget());
        REQUIRE(detailsOrNull != nullptr);
        hasOpened = true;
        if (duringEdit != nullptr)
        {
            duringEdit();
        }
        QPushButton* addOrNull = detailsOrNull->findChild<QPushButton*>(QStringLiteral("renderGraphAdd_shaders"));
        REQUIRE(addOrNull != nullptr);
        addOrNull->click();
        detailsOrNull->accept();
    });
    REQUIRE(inoutWorkspace.GetCanvas().ActivateNode(node) == true);
    return hasOpened;
}

/// Add a ComputePipeline to the shown configuration, which leaves the draft with unsaved edits.
QString AddComputePass(RendererWorkspace& inoutWorkspace)
{
    QComboBox* kindsOrNull = inoutWorkspace.findChild<QComboBox*>(QStringLiteral("renderGraphNewKind"));
    QPushButton* addOrNull = inoutWorkspace.findChild<QPushButton*>(QStringLiteral("renderGraphAddNode"));
    REQUIRE(kindsOrNull != nullptr);
    REQUIRE(addOrNull != nullptr);
    kindsOrNull->setCurrentText(QStringLiteral("ComputePipeline"));
    addOrNull->click();
    REQUIRE(inoutWorkspace.GetDocument().IsDirty() == true);
    return QStringLiteral("computepipeline");
}

/// Whether the canvas context menu of the selected node offers Details.
[[nodiscard]] bool CanOpenDetailsFromMenu(RenderGraphCanvas& inoutCanvas, const QString& node)
{
    bool isEnabled = false;
    QObject scope;
    QTimer::singleShot(0, &scope, [&]() {
        QMenu* menuOrNull = qobject_cast<QMenu*>(QApplication::activePopupWidget());
        REQUIRE(menuOrNull != nullptr);
        const QAction* detailsOrNull = menuOrNull->findChild<QAction*>(QStringLiteral("renderGraphEditNodeAction"));
        isEnabled = detailsOrNull != nullptr && detailsOrNull->isEnabled() == true;
        menuOrNull->close();
    });
    Q_EMIT inoutCanvas.ContextMenuRequested(node, inoutCanvas.mapToGlobal(QPoint()));
    return isEnabled;
}

[[nodiscard]] int32 GetEntryLine(RendererWorkspace& inoutWorkspace, const QString& file, const QString& function)
{
    return FindRenderGraphEntryFunctionLine(inoutWorkspace.GetDocument().GetDraft(file), function);
}

[[nodiscard]] int32 GetCaretLine(const CodeDocumentTab& tab)
{
    return tab.GetEditor().textCursor().blockNumber() + 1;
}

void SetCaret(CodeDocumentTab& inoutTab, int32 line, int32 column)
{
    CodeEditor& editor = inoutTab.GetEditor();
    const QTextBlock block = editor.document()->findBlockByNumber(line - 1);
    REQUIRE(block.isValid() == true);
    QTextCursor cursor(block);
    cursor.setPosition(block.position() + column - 1);
    editor.setTextCursor(cursor);
}

int32 CountShownRows(QTreeWidget& inoutTree)
{
    int32 count = 0;
    for (QTreeWidgetItemIterator item(&inoutTree); *item != nullptr; ++item)
    {
        count += (*item)->isHidden() == false ? 1 : 0;
    }
    return count;
}

struct Fixture final
{
    QTemporaryDir Project;
    QString Package = MakePackage(Project);
    CodeEditorArea Code;
    RendererWorkspace Workspace{ToolingPaths{}};

    Fixture()
    {
        Workspace.SetCodeEditorArea(Code);
        Workspace.SetProject(Project.path(), 1);
        REQUIRE(Workspace.OpenGraph(QDir(Package).filePath(ROOT_GRAPH)) == true);
        Workspace.SetLivePreview(false);
    }
};
} // namespace

TEST_CASE("Shaders shows and opens the selected entry when two stages share a source",
          "[editor][render-graph][rw2][shader-entry]")
{
    Fixture fixture;
    RendererWorkspace& workspace = fixture.Workspace;
    RenderGraphDocument& document = workspace.GetDocument();
    QByteArray manifest = document.GetDraft(MANIFEST);
    manifest.replace(MISS.toString().toUtf8(), GENERATE.toString().toUtf8());
    REQUIRE(document.SetText(MANIFEST, manifest) == RenderGraphDocumentStatus::Ok);
    const QByteArray combined = document.GetDraft(GENERATE) + '\n' + document.GetDraft(MISS);
    REQUIRE(document.SetText(GENERATE, combined) == RenderGraphDocumentStatus::Ok);
    const uint64 revision = document.GetRevision();
    EnterInstance(workspace.GetCanvas(), QStringLiteral("transport"));
    SelectOnCanvas(workspace.GetCanvas(), TRACE);
    QWidget* properties = workspace.findChild<QWidget*>(QStringLiteral("renderGraphProperties"));
    REQUIRE(properties != nullptr);
    QTableWidget* shaders = properties->findChild<QTableWidget*>(QStringLiteral("shaders"));
    QLineEdit* program = properties->findChild<QLineEdit*>(QStringLiteral("renderGraphProgramName"));
    QLineEdit* entry = properties->findChild<QLineEdit*>(QStringLiteral("renderGraphEntryPoint"));
    QLineEdit* source = properties->findChild<QLineEdit*>(QStringLiteral("renderGraphProgramSource"));
    QPushButton* open = properties->findChild<QPushButton*>(QStringLiteral("renderGraphOpenEntryPoint"));
    REQUIRE(shaders != nullptr);
    REQUIRE(program != nullptr);
    REQUIRE(entry != nullptr);
    REQUIRE(source != nullptr);
    REQUIRE(open != nullptr);
    CHECK(entry->isReadOnly() == true);
    CHECK(program->text() == QStringLiteral("Generate"));
    CHECK(entry->text() == QStringLiteral("GenerateRay"));
    CHECK(source->text() == GENERATE);
    shaders->setCurrentCell(1, 2);
    CHECK(program->text() == QStringLiteral("Miss"));
    CHECK(entry->text() == QStringLiteral("ShadeMiss"));
    CHECK(source->text() == GENERATE);
    REQUIRE(open->isEnabled() == true);
    open->click();
    CodeDocumentTab* tabOrNull = fixture.Code.GetActiveTabOrNull();
    REQUIRE(tabOrNull != nullptr);
    CHECK(tabOrNull->GetPath() == GENERATE);
    CHECK(GetCaretLine(*tabOrNull) == GetEntryLine(workspace, GENERATE, QStringLiteral("ShadeMiss")));
    CHECK(document.GetRevision() == revision);
}

TEST_CASE("RW2 canvas opens Generate on the nested trace pass at its entry in its context",
          "[editor][render-graph][rw2]")
{
    Fixture fixture;
    RendererWorkspace& workspace = fixture.Workspace;
    RenderGraphCanvas& canvas = workspace.GetCanvas();
    EnterInstance(canvas, QStringLiteral("transport"));
    SelectOnCanvas(canvas, TRACE);

    // The stage bar lists the pass's three ray stages; Generate opens through the production signal.
    RenderGraphStageBar& stages = canvas.GetStageBar();
    REQUIRE(stages.GetNode() == TRACE);
    REQUIRE(stages.GetStages().size() == 3);
    QToolButton* generateOrNull =
        stages.findChild<QToolButton*>(QStringLiteral("renderGraphStageAction:ray_generation"));
    REQUIRE(generateOrNull != nullptr);
    CHECK(generateOrNull->text() == QStringLiteral("Generate"));
    CHECK(generateOrNull->toolTip().contains(QStringLiteral("GenerateRay")) == true);
    generateOrNull->click();

    CodeDocumentTab* tabOrNull = fixture.Code.GetActiveTabOrNull();
    REQUIRE(tabOrNull != nullptr);
    CHECK(tabOrNull->GetPath() == GENERATE);
    const int32 entry = GetEntryLine(workspace, GENERATE, QStringLiteral("GenerateRay"));
    REQUIRE(entry > 1);
    CHECK(GetCaretLine(*tabOrNull) == entry);
    const RenderGraphShaderTarget& target = workspace.GetShaderTarget();
    CHECK(target.Callers == QStringList{QStringLiteral("main.lurender.json#Default/transport")});
    CHECK(target.Node == TRACE);
    CHECK(target.Label == QStringLiteral("Generate"));
    CHECK(target.Source == GENERATE);
    CHECK(target.Manifest == MANIFEST);
    REQUIRE(target.Program.isEmpty() == false);
    // The context follows the stage's program: applied once the tab's contexts are listed.
    const RenderGraphShaderAssistance* assistanceOrNull = tabOrNull->findChild<RenderGraphShaderAssistance*>();
    REQUIRE(assistanceOrNull != nullptr);
    CHECK((assistanceOrNull->GetPreferredContext() == target.Program ||
           assistanceOrNull->GetSelectedContext() == target.Program));
    RenderGraphShaderNavigationBar* barOrNull = workspace.GetShaderNavigationOrNull();
    REQUIRE(barOrNull != nullptr);
    CHECK(barOrNull->GetLocationText().startsWith(QStringLiteral("transport / trace · Generate")) == true);

    // A failed stage reports on the canvas, where the author acted, and moves nothing.
    Q_EMIT canvas.ShaderStageRequested(TRACE, QStringLiteral("any_hit"));
    CHECK(canvas.GetNavigationProblem().contains(QStringLiteral("no shader stage")) == true);
    CHECK(fixture.Code.GetActiveTabOrNull() == tabOrNull);
    QString reason;
    CHECK(workspace.OpenShaderStage(LIBRARY,
                                    LIBRARY_CONFIGURATION,
                                    QStringLiteral("missing"),
                                    QStringLiteral("miss"),
                                    reason) == false);
    CHECK(reason.isEmpty() == false);

    // The context menu offers the same stages, opening Miss at its entry.
    bool hasMenu = false;
    QTimer::singleShot(0, &workspace, [&hasMenu]() {
        QMenu* menuOrNull = qobject_cast<QMenu*>(QApplication::activePopupWidget());
        REQUIRE(menuOrNull != nullptr);
        QMenu* shadersOrNull = menuOrNull->findChild<QMenu*>(QStringLiteral("renderGraphViewShaders"));
        REQUIRE(shadersOrNull != nullptr);
        QAction* missOrNull = shadersOrNull->findChild<QAction*>(QStringLiteral("renderGraphViewShaderStage:miss"));
        REQUIRE(missOrNull != nullptr);
        hasMenu = true;
        menuOrNull->close();
        missOrNull->trigger();
    });
    // The keyboard Menu key opens the selected node's menu at its centre.
    QContextMenuEvent keyboardMenu(QContextMenuEvent::Keyboard, QPoint(), canvas.viewport()->mapToGlobal(QPoint()));
    QCoreApplication::sendEvent(canvas.viewport(), &keyboardMenu);
    REQUIRE(hasMenu == true);
    CodeDocumentTab* missTabOrNull = fixture.Code.GetActiveTabOrNull();
    REQUIRE(missTabOrNull != nullptr);
    CHECK(missTabOrNull->GetPath() == MISS);
    CHECK(GetCaretLine(*missTabOrNull) == GetEntryLine(workspace, MISS, QStringLiteral("ShadeMiss")));

    // Return opens node Details for the selected pass.
    bool hasDetails = false;
    QTimer::singleShot(0, &workspace, [&hasDetails]() {
        QDialog* dialogOrNull = qobject_cast<QDialog*>(QApplication::activeModalWidget());
        hasDetails = dialogOrNull != nullptr;
        if (dialogOrNull != nullptr)
        {
            dialogOrNull->reject();
        }
    });
    QTest::keyClick(&canvas, Qt::Key_Return);
    CHECK(hasDetails == true);

    // Return on a Subgraph enters it.
    REQUIRE(canvas.GetHistory().VisitAncestor(0) == true);
    SelectOnCanvas(canvas, QStringLiteral("transport2"));
    QTest::keyClick(&canvas, Qt::Key_Return);
    CHECK(canvas.GetFile() == LIBRARY);
    CHECK(canvas.GetHistory().GetPath().constLast().Instance == QStringLiteral("transport2"));
}

TEST_CASE("RW2 pin keeps a dirty shader while another instance is inspected and Back restores it",
          "[editor][render-graph][rw2]")
{
    Fixture fixture;
    RendererWorkspace& workspace = fixture.Workspace;
    RenderGraphCanvas& canvas = workspace.GetCanvas();
    EnterInstance(canvas, QStringLiteral("transport"));
    SelectOnCanvas(canvas, TRACE);
    QString reason;
    REQUIRE(
        workspace.OpenShaderStage(LIBRARY, LIBRARY_CONFIGURATION, TRACE, QStringLiteral("ray_generation"), reason) ==
        true);
    CodeDocumentTab* pinnedOrNull = fixture.Code.GetActiveTabOrNull();
    REQUIRE(pinnedOrNull != nullptr);
    REQUIRE(pinnedOrNull->GetPath() == GENERATE);

    // Make the shader dirty through the editor, then place the caret.
    QTextCursor edit(pinnedOrNull->GetEditor().document());
    edit.movePosition(QTextCursor::End);
    edit.insertText(QStringLiteral("\n// pinned edit\n"));
    pinnedOrNull->GetEditor().setTextCursor(edit);
    REQUIRE(workspace.GetDocument().IsFileDirty(GENERATE) == true);
    const QByteArray dirty = workspace.GetDocument().GetDraft(GENERATE);
    SetCaret(*pinnedOrNull, 3, 2);

    RenderGraphShaderNavigationBar* barOrNull = workspace.GetShaderNavigationOrNull();
    REQUIRE(barOrNull != nullptr);
    QToolButton* pinOrNull = barOrNull->findChild<QToolButton*>(QStringLiteral("renderGraphShaderPin"));
    REQUIRE(pinOrNull != nullptr);
    pinOrNull->click();
    REQUIRE(workspace.IsShaderPinned() == true);
    CHECK(pinnedOrNull->IsPreview() == false);
    CHECK(barOrNull->IsPinned() == true);
    CHECK(workspace.GetShaderPin().Target.Callers ==
          QStringList{QStringLiteral("main.lurender.json#Default/transport")});

    // Frame the pinned pass, then leave it for the other instance of the same node.
    RenderGraphViewState framing = canvas.CaptureViewState();
    framing.Zoom = 1.25;
    framing.CentreScene += QPointF(40, 20);
    REQUIRE(canvas.RestoreViewState(framing) == true);
    const RenderGraphViewState pinnedView = canvas.CaptureViewState();
    EnterInstance(canvas, QStringLiteral("transport2"));
    SelectOnCanvas(canvas, TRACE);

    // The pin holds: canvas selection does not follow into the pinned tab, and the other instance's
    // resources are what the canvas and inspector now describe.
    CHECK(fixture.Code.GetActiveTabOrNull() == pinnedOrNull);
    CHECK(workspace.GetShaderPin().Target.Callers ==
          QStringList{QStringLiteral("main.lurender.json#Default/transport")});
    CHECK(workspace.GetSelection() == LIBRARY + QStringLiteral("#") + LIBRARY_CONFIGURATION + QStringLiteral("/trace"));
    CHECK(canvas.GetHistory().GetPath().constLast().Instance == QStringLiteral("transport2"));
    CHECK(canvas.GetSelectedNodes() == QStringList{TRACE});

    // Back returns with caller, framing, caret, context and the dirty draft intact.
    QToolButton* backOrNull = barOrNull->findChild<QToolButton*>(QStringLiteral("renderGraphShaderBack"));
    REQUIRE(backOrNull != nullptr);
    REQUIRE(backOrNull->isEnabled() == true);
    backOrNull->click();
    CHECK(barOrNull->GetMessage().isEmpty() == true);
    CHECK(canvas.GetHistory().GetPath().constLast().Instance == QStringLiteral("transport"));
    CHECK(canvas.GetSelectedNodes() == QStringList{TRACE});
    const RenderGraphViewState restored = canvas.CaptureViewState();
    CHECK(qAbs(restored.Zoom - pinnedView.Zoom) < 1e-6);
    CHECK(QLineF(restored.CentreScene, pinnedView.CentreScene).length() < 1.0);
    REQUIRE(fixture.Code.GetActiveTabOrNull() == pinnedOrNull);
    CHECK(GetCaretLine(*pinnedOrNull) == 3);
    CHECK(pinnedOrNull->GetEditor().textCursor().positionInBlock() == 1);
    CHECK(workspace.GetDocument().GetDraft(GENERATE) == dirty);
    CHECK(workspace.GetShaderTarget().Callers == QStringList{QStringLiteral("main.lurender.json#Default/transport")});

    // Forward goes to the other instance again.
    QToolButton* forwardOrNull = barOrNull->findChild<QToolButton*>(QStringLiteral("renderGraphShaderForward"));
    REQUIRE(forwardOrNull != nullptr);
    REQUIRE(forwardOrNull->isEnabled() == true);
    forwardOrNull->click();
    CHECK(canvas.GetHistory().GetPath().constLast().Instance == QStringLiteral("transport2"));
}

TEST_CASE("RW2 stale, rebound, deleted and closed targets cannot hijack a pin or focus", "[editor][render-graph][rw2]")
{
    Fixture fixture;
    RendererWorkspace& workspace = fixture.Workspace;
    RenderGraphCanvas& canvas = workspace.GetCanvas();
    EnterInstance(canvas, QStringLiteral("transport"));
    SelectOnCanvas(canvas, TRACE);
    QString reason;
    REQUIRE(
        workspace.OpenShaderStage(LIBRARY, LIBRARY_CONFIGURATION, TRACE, QStringLiteral("ray_generation"), reason) ==
        true);
    CodeDocumentTab* pinnedOrNull = fixture.Code.GetActiveTabOrNull();
    REQUIRE(pinnedOrNull != nullptr);
    REQUIRE(workspace.SetShaderPinned(true) == true);
    RenderGraphShaderNavigationBar* barOrNull = workspace.GetShaderNavigationOrNull();
    REQUIRE(barOrNull != nullptr);

    SECTION("a rebound pass reports Reselect without changing the pin")
    {
        const RenderGraphShaderTarget pinned = workspace.GetShaderPin().Target;
        // Point the Generate program at the Miss source: same slot and program, another source.
        QByteArray manifest = workspace.GetDocument().GetDraft(MANIFEST);
        QJsonObject record = QJsonDocument::fromJson(manifest).object();
        QJsonArray programs = record.value(QStringLiteral("programs")).toArray();
        for (qsizetype index = 0; index < programs.size(); ++index)
        {
            QJsonObject program = programs.at(index).toObject();
            if (program.value(QStringLiteral("id")).toString() == pinned.Program)
            {
                program.insert(QStringLiteral("source"), MISS);
                programs.replace(index, program);
            }
        }
        record.insert(QStringLiteral("programs"), programs);
        REQUIRE(workspace.GetDocument().SetText(MANIFEST, QJsonDocument(record).toJson()) ==
                RenderGraphDocumentStatus::Ok);
        Q_EMIT workspace.DocumentChanged();
        CHECK(workspace.IsShaderPinned() == true);
        CHECK(workspace.GetShaderPin().Target == pinned);
        CHECK(barOrNull->GetPinProblem().contains(QStringLiteral("Reselect")) == true);
        CHECK(fixture.Code.GetActiveTabOrNull() == pinnedOrNull);
        // Reselect pins what the pass compiles now.
        CHECK(workspace.ReselectShaderPin() == true);
        CHECK(workspace.GetShaderPin().Target.Source == MISS);
        CHECK(barOrNull->GetPinProblem().isEmpty() == true);
    }
    SECTION("a deleted pass cannot be restored and leaves focus")
    {
        EnterInstance(canvas, QStringLiteral("transport2"));
        SelectOnCanvas(canvas, TRACE);
        // Remove transport from the root graph: the pin and its Back entry name a deleted caller.
        REQUIRE(canvas.GetHistory().VisitAncestor(0) == true);
        REQUIRE(workspace.SelectNode(ROOT_GRAPH, DEFAULT, QStringLiteral("transport")) == true);
        workspace.RemoveSelectedNodes();
        CHECK(barOrNull->GetPinProblem().contains(QStringLiteral("Unpin")) == true);
        canvas.setFocus();
        QWidget* focusOrNull = QApplication::focusWidget();
        const QVector<RenderGraphHistoryLocation> path = canvas.GetHistory().GetPath();
        CHECK(workspace.StepShaderLocation(false) == false);
        CHECK(barOrNull->GetMessage().contains(QStringLiteral("Back skipped")) == true);
        CHECK(QApplication::focusWidget() == focusOrNull);
        CHECK(canvas.GetHistory().GetPath().size() == path.size());
        QToolButton* unpinOrNull = barOrNull->findChild<QToolButton*>(QStringLiteral("renderGraphShaderUnpin"));
        REQUIRE(unpinOrNull != nullptr);
        unpinOrNull->click();
        CHECK(workspace.IsShaderPinned() == false);
    }
    SECTION("closing the pinned tab releases the pin and following cannot resurrect it")
    {
        workspace.show();
        fixture.Code.show();
        fixture.Code.CloseSessionTab(*pinnedOrNull);
        QCoreApplication::processEvents();
        CHECK(workspace.IsShaderPinned() == false);
        // Another instance's selection does not reopen the closed shader or take focus.
        EnterInstance(canvas, QStringLiteral("transport2"));
        canvas.setFocus();
        QWidget* focusOrNull = QApplication::focusWidget();
        SelectOnCanvas(canvas, TRACE);
        CHECK(QApplication::focusWidget() == focusOrNull);
        for (CodeDocumentTab* tab : fixture.Code.GetTabs())
        {
            CHECK(tab->GetPath() != GENERATE);
        }
    }
}

TEST_CASE("RW2 following shows the same stage of the next pass without focus", "[editor][render-graph][rw2]")
{
    Fixture fixture;
    RendererWorkspace& workspace = fixture.Workspace;
    RenderGraphCanvas& canvas = workspace.GetCanvas();
    workspace.show();
    fixture.Code.show();
    EnterInstance(canvas, QStringLiteral("transport"));
    SelectOnCanvas(canvas, TRACE);
    QString reason;
    REQUIRE(workspace.OpenShaderStage(LIBRARY, LIBRARY_CONFIGURATION, TRACE, QStringLiteral("miss"), reason) == true);
    EnterInstance(canvas, QStringLiteral("transport2"));
    canvas.setFocus();
    QWidget* focusOrNull = QApplication::focusWidget();
    SelectOnCanvas(canvas, TRACE);
    // The same slot of transport2/trace: same file, the header now names the other instance.
    CHECK(workspace.GetShaderTarget().Callers == QStringList{QStringLiteral("main.lurender.json#Default/transport2")});
    CHECK(workspace.GetShaderTarget().Label == QStringLiteral("Miss"));
    CHECK(QApplication::focusWidget() == focusOrNull);
    REQUIRE(fixture.Code.GetActiveTabOrNull() != nullptr);
    CHECK(fixture.Code.GetActiveTabOrNull()->GetPath() == MISS);
}

TEST_CASE("RW2 Back returns from a followed Used By row to the dirty caret", "[editor][render-graph][rw2]")
{
    Fixture fixture;
    RendererWorkspace& workspace = fixture.Workspace;
    RenderGraphShaderUsagesWindow usages;
    workspace.SetShaderUsagesWindow(&usages);
    QString reason;
    REQUIRE(
        workspace.OpenShaderStage(LIBRARY, LIBRARY_CONFIGURATION, TRACE, QStringLiteral("ray_generation"), reason) ==
        true);
    CodeDocumentTab* tabOrNull = fixture.Code.GetActiveTabOrNull();
    REQUIRE(tabOrNull != nullptr);
    QTextCursor edit(tabOrNull->GetEditor().document());
    edit.insertText(QStringLiteral("// dirty\n"));
    REQUIRE(workspace.GetDocument().IsFileDirty(GENERATE) == true);
    SetCaret(*tabOrNull, 4, 3);
    REQUIRE(workspace.ShowShaderUsages(GENERATE) == true);
    REQUIRE(usages.GetResultCount() > 0);
    int32 traceRow = -1;
    for (int32 index = 0; index < usages.GetResultCount(); ++index)
    {
        if (usages.GetUsages().Uses.at(index).Node == TRACE)
        {
            traceRow = index;
        }
    }
    REQUIRE(traceRow >= 0);
    REQUIRE(usages.ActivateResult(traceRow) == true);
    CHECK(workspace.GetCanvas().GetSelectedNodes() == QStringList{TRACE});
    REQUIRE(workspace.StepShaderLocation(false) == true);
    REQUIRE(fixture.Code.GetActiveTabOrNull() == tabOrNull);
    CHECK(GetCaretLine(*tabOrNull) == 4);
    CHECK(tabOrNull->GetEditor().textCursor().positionInBlock() == 2);
    CHECK(workspace.GetDocument().IsFileDirty(GENERATE) == true);
    workspace.SetShaderUsagesWindow(nullptr);
}

TEST_CASE("RW2 Shader Explorer opens stages and sources with the canvas hidden", "[editor][render-graph][rw2]")
{
    Fixture fixture;
    RendererWorkspace& workspace = fixture.Workspace;
    workspace.GetCanvas().hide();
    RenderGraphShaderExplorerWindow explorer;
    workspace.SetShaderExplorerWindow(&explorer);
    REQUIRE(explorer.GetExplorer().Stages.isEmpty() == false);

    // From a file: reveal its source row, then its stages are listed under their passes.
    REQUIRE(workspace.OpenGraphSource(GENERATE) == true);
    REQUIRE(workspace.ShowInShaderExplorer(GENERATE) == true);
    const QTreeWidgetItem* currentOrNull = explorer.GetTree().currentItem();
    REQUIRE(currentOrNull != nullptr);
    CHECK(currentOrNull->text(0) == GENERATE);

    // Open transport2's Generate: the source opens at its entry with that pass as the target.
    int32 stageIndex = -1;
    for (qsizetype index = 0; index < explorer.GetExplorer().Stages.size(); ++index)
    {
        const RenderGraphShaderExplorerStage& stage = explorer.GetExplorer().Stages.at(index);
        if (stage.RootConfiguration == DEFAULT && stage.Target.Label == QStringLiteral("Generate") &&
            stage.Target.Callers == QStringList{QStringLiteral("main.lurender.json#Default/transport2")})
        {
            stageIndex = static_cast<int32>(index);
        }
    }
    REQUIRE(stageIndex >= 0);
    REQUIRE(explorer.SelectStage(stageIndex) == true);
    REQUIRE(explorer.CopyCurrentProgram() == true);
    CHECK(QApplication::clipboard()->text() == explorer.GetExplorer().Stages.at(stageIndex).Target.Program);
    REQUIRE(explorer.OpenCurrent() == true);
    CHECK(explorer.GetStatus().isEmpty() == true);
    REQUIRE(fixture.Code.GetActiveTabOrNull() != nullptr);
    CHECK(fixture.Code.GetActiveTabOrNull()->GetPath() == GENERATE);
    CHECK(GetCaretLine(*fixture.Code.GetActiveTabOrNull()) ==
          GetEntryLine(workspace, GENERATE, QStringLiteral("GenerateRay")));
    CHECK(workspace.GetShaderTarget().Callers == QStringList{QStringLiteral("main.lurender.json#Default/transport2")});

    // A stale row reports its repair in the window instead of opening another program.
    REQUIRE(workspace.SelectNode(ROOT_GRAPH, DEFAULT, QStringLiteral("transport2")) == true);
    workspace.RemoveSelectedNodes();
    REQUIRE(explorer.SelectStage(stageIndex) == true);
    CHECK(explorer.OpenCurrent() == false);
    CHECK(explorer.GetStatus().contains(QStringLiteral("Refresh")) == true);

    // Filtering keeps a stage's pass and configuration visible.
    explorer.Refresh();
    explorer.SetFilter(QStringLiteral("ShadeClosest"));
    bool hasVisibleStage = false;
    for (QTreeWidgetItemIterator item(&explorer.GetTree()); *item != nullptr; ++item)
    {
        if ((*item)->isHidden() == false && (*item)->data(0, RenderGraphShaderExplorerWindow::STAGE_ROLE).toInt() >= 0)
        {
            hasVisibleStage = true;
            CHECK((*item)->text(0).contains(QStringLiteral("ShadeClosest")) == true);
        }
    }
    CHECK(hasVisibleStage == true);
    workspace.SetShaderExplorerWindow(nullptr);
}

TEST_CASE("An unmatched Shader Explorer search explains itself beside the package summary",
          "[editor][render-graph][rw2][empty-search]")
{
    RenderGraphShaderExplorerWindow explorer;
    explorer.show();
    QLineEdit* filterOrNull = explorer.findChild<QLineEdit*>(QStringLiteral("renderGraphShaderExplorerFilter"));
    const QLabel* summaryOrNull = explorer.findChild<QLabel*>(QStringLiteral("renderGraphShaderExplorerSummary"));
    const QLabel* noMatchesOrNull = explorer.findChild<QLabel*>(QStringLiteral("renderGraphShaderExplorerNoMatches"));
    REQUIRE(filterOrNull != nullptr);
    REQUIRE(summaryOrNull != nullptr);
    REQUIRE(noMatchesOrNull != nullptr);
    // Without a package there is nothing to search: the summary already explains the empty tree.
    explorer.Refresh();
    filterOrNull->setText(QStringLiteral("absent"));
    CHECK(noMatchesOrNull->isVisible() == false);
    CHECK(summaryOrNull->text().contains(QStringLiteral("Open a render graph")) == true);

    Fixture fixture;
    fixture.Workspace.SetShaderExplorerWindow(&explorer);
    REQUIRE(explorer.GetExplorer().Stages.isEmpty() == false);
    const QString summary = summaryOrNull->text();
    // The filter outlives a rebuild, and so does its explanation.
    CHECK(noMatchesOrNull->isVisible() == true);
    filterOrNull->setText(QStringLiteral("<b>absent</b>"));
    CHECK(CountShownRows(explorer.GetTree()) == 0);
    CHECK(noMatchesOrNull->isVisible() == true);
    CHECK(noMatchesOrNull->textFormat() == Qt::PlainText);
    CHECK(noMatchesOrNull->text() == QStringLiteral("No passes, stages or sources match “<b>absent</b>”. Clear the "
                                                    "search to show every row."));
    CHECK(summaryOrNull->isVisible() == true);
    CHECK(summaryOrNull->text() == summary);
    filterOrNull->setText(QStringLiteral("ShadeClosest"));
    CHECK(CountShownRows(explorer.GetTree()) > 0);
    CHECK(noMatchesOrNull->isVisible() == false);
    filterOrNull->setText(QStringLiteral("absent"));
    CHECK(noMatchesOrNull->isVisible() == true);
    filterOrNull->clear();
    CHECK(noMatchesOrNull->isVisible() == false);
    fixture.Workspace.SetShaderExplorerWindow(nullptr);
}

TEST_CASE("RW2 shader visits are bounded and skip unchanged locations", "[editor][render-graph][rw2]")
{
    RenderGraphShaderVisits visits;
    RenderGraphShaderLocation location;
    location.File = GENERATE;
    for (int32 line = 1; line <= RenderGraphShaderVisits::MAX_VISITS + 4; ++line)
    {
        location.Line = line;
        visits.Record(location);
    }
    CHECK(visits.GetBackCount() == RenderGraphShaderVisits::MAX_VISITS);
    // Recording the same location again refreshes it instead of adding an entry.
    location.Context = QStringLiteral("Generate");
    visits.Record(location);
    CHECK(visits.GetBackCount() == RenderGraphShaderVisits::MAX_VISITS);
    REQUIRE(visits.PeekBackOrNull() != nullptr);
    CHECK(visits.PeekBackOrNull()->Context == QStringLiteral("Generate"));
    RenderGraphShaderLocation current;
    current.File = MISS;
    visits.CommitBack(current);
    CHECK(visits.CanGoForward() == true);
    visits.Record(current);
    CHECK(visits.CanGoForward() == false);
    visits.DropBack();
    visits.Reset();
    CHECK(visits.CanGoBack() == false);

    RenderGraphShaderTarget target;
    target.Callers = {QStringLiteral("main.lurender.json#Default/transport")};
    target.Graph = LIBRARY;
    target.Configuration = LIBRARY_CONFIGURATION;
    const QVector<RenderGraphHistoryLocation> path = MakeRenderGraphShaderPath(target);
    REQUIRE(path.size() == 2);
    CHECK(path.at(0).File == ROOT_GRAPH);
    CHECK(path.at(1).Instance == QStringLiteral("transport"));
    CHECK(MakeRenderGraphShaderCallers(path) == target.Callers);
}

TEST_CASE("RW3 reveals both directions of a paired binding and returns to the original caller",
          "[editor][render-graph][rw3]")
{
    Fixture fixture;
    RendererWorkspace& workspace = fixture.Workspace;
    RenderGraphCanvas& canvas = workspace.GetCanvas();
    workspace.resize(1200, 800);
    workspace.show();
    workspace.findChild<QWidget*>(QStringLiteral("renderGraphProperties"))->hide();
    EnterInstance(canvas, QStringLiteral("transport2"));
    const uint64 revision = workspace.GetDocument().GetRevision();
    const QString endpoint = QStringLiteral("trace.color");
    for (const bool isOutput : {true, false})
    {
        const QPointF position = canvas.GetPortPosition(endpoint, isOutput);
        REQUIRE(position.isNull() == false);
        canvas.centerOn(position);
        QTimer::singleShot(0, &canvas, []() {
            QMenu* menuOrNull = qobject_cast<QMenu*>(QApplication::activePopupWidget());
            REQUIRE(menuOrNull != nullptr);
            QAction* revealOrNull = menuOrNull->findChild<QAction*>(QStringLiteral("renderGraphRevealBinding"));
            menuOrNull->close();
            REQUIRE(revealOrNull != nullptr);
            revealOrNull->trigger();
        });
        const QPoint point = canvas.mapFromScene(position);
        QContextMenuEvent event(QContextMenuEvent::Mouse, point, canvas.viewport()->mapToGlobal(point));
        QApplication::sendEvent(canvas.viewport(), &event);
        REQUIRE(fixture.Code.GetActiveTabOrNull() != nullptr);
        CHECK(fixture.Code.GetActiveTabOrNull()->GetPath() == GENERATE);
        QComboBox* bindingsOrNull = fixture.Code.findChild<QComboBox*>(QStringLiteral("shaderApiBindings"));
        REQUIRE(bindingsOrNull != nullptr);
        REQUIRE(bindingsOrNull->currentData().toString() == endpoint);
        CHECK(bindingsOrNull->currentText().contains(isOutput == true ? QStringLiteral("Output trace.color")
                                                                      : QStringLiteral("Input trace.color")) == true);
    }
    REQUIRE(workspace.SetShaderPinned(true) == true);
    EnterInstance(canvas, QStringLiteral("transport"));
    QPushButton* showOrNull = fixture.Code.findChild<QPushButton*>(QStringLiteral("shaderApiShowPort"));
    REQUIRE(showOrNull != nullptr);
    showOrNull->click();
    CHECK(canvas.GetHistory().GetPath().constLast().Instance == QStringLiteral("transport2"));
    CHECK(canvas.GetSelectedNodes() == QStringList{QString(TRACE)});
    CHECK(workspace.GetDocument().GetRevision() == revision);
}

TEST_CASE("RW3 a workspace closes after the Code area that shows its pass bindings", "[editor][render-graph][rw3]")
{
    QTemporaryDir project;
    const QString package = MakePackage(project);
    // The main window may destroy its Code area first, as this scope does. The bindings go with it, and
    // AddressSanitizer reports a workspace that still reads them.
    RendererWorkspace workspace(ToolingPaths{});
    CodeEditorArea code;
    workspace.SetCodeEditorArea(code);
    workspace.SetProject(project.path(), 1);
    REQUIRE(workspace.OpenGraph(QDir(package).filePath(ROOT_GRAPH)) == true);
    workspace.SetLivePreview(false);
    EnterInstance(workspace.GetCanvas(), QStringLiteral("transport"));
    SelectOnCanvas(workspace.GetCanvas(), TRACE);
    QString reason;
    REQUIRE(
        workspace.OpenShaderStage(LIBRARY, LIBRARY_CONFIGURATION, TRACE, QStringLiteral("ray_generation"), reason) ==
        true);
    const QComboBox* bindingsOrNull = code.findChild<QComboBox*>(QStringLiteral("shaderApiBindings"));
    REQUIRE(bindingsOrNull != nullptr);
    CHECK(bindingsOrNull->count() > 0);
    CHECK(workspace.SetShaderPinned(true) == true);
}

TEST_CASE("RW3 Details previews the named access repair and commits the linked pass and shader together",
          "[editor][render-graph][rw3]")
{
    Fixture fixture;
    RendererWorkspace& workspace = fixture.Workspace;
    RenderGraphCanvas& canvas = workspace.GetCanvas();
    QWidget* propertiesOrNull = workspace.findChild<QWidget*>(QStringLiteral("renderGraphProperties"));
    REQUIRE(propertiesOrNull != nullptr);
    propertiesOrNull->hide();
    EnterInstance(canvas, QStringLiteral("transport"));
    SelectOnCanvas(canvas, TRACE);
    RenderGraphDocument& document = workspace.GetDocument();
    const RenderGraphSnapshot before = document.CaptureRecoverySnapshot(RenderGraphSource::Draft);
    const uint64 revision = document.GetRevision();
    bool hasReviewed = false;
    QTimer::singleShot(0, &workspace, [&]() {
        QDialog* detailsOrNull = qobject_cast<QDialog*>(QApplication::activeModalWidget());
        REQUIRE(detailsOrNull != nullptr);
        REQUIRE(propertiesOrNull->isHidden() == true);
        QLabel* errorOrNull = detailsOrNull->findChild<QLabel*>(QStringLiteral("renderGraphNodeError"));
        REQUIRE(errorOrNull != nullptr);
        for (const bool shouldAccept : {false, true})
        {
            QComboBox* accessOrNull =
                detailsOrNull->findChild<QComboBox*>(QStringLiteral("renderGraphWritableTextureAccess"));
            REQUIRE(accessOrNull != nullptr);
            QTimer::singleShot(0, detailsOrNull, [shouldAccept, &hasReviewed]() {
                QMessageBox* reviewOrNull = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
                REQUIRE(reviewOrNull != nullptr);
                CHECK(reviewOrNull->defaultButton() == reviewOrNull->button(QMessageBox::Cancel));
                CHECK(reviewOrNull->text().contains(GENERATE) == true);
                CHECK(reviewOrNull->detailedText().contains(QStringLiteral("+ #include \"graph_resources.luslh\"")) ==
                      true);
                CHECK(reviewOrNull->detailedText().contains(QStringLiteral("- float32x3 GenerateRay")) == true);
                CHECK(reviewOrNull->detailedText().contains(QStringLiteral("trace.color")) == true);
                CHECK(reviewOrNull->detailedText().contains(LIBRARY_CONFIGURATION) == true);
                hasReviewed = true;
                if (shouldAccept == true)
                {
                    for (QAbstractButton* button : reviewOrNull->buttons())
                    {
                        if (reviewOrNull->buttonRole(button) == QMessageBox::AcceptRole)
                        {
                            button->click();
                            return;
                        }
                    }
                }
                reviewOrNull->reject();
            });
            accessOrNull->setCurrentIndex(1);
            if (shouldAccept == false)
            {
                REQUIRE(hasReviewed == true);
                CHECK(document.GetRevision() == revision);
                CHECK(document.CaptureRecoverySnapshot(RenderGraphSource::Draft) == before);
                CHECK(errorOrNull->text().contains(QStringLiteral("retry")) == true);
                hasReviewed = false;
            }
        }
        CHECK(errorOrNull->text().isEmpty() == true);
        detailsOrNull->accept();
    });
    REQUIRE(canvas.ActivateNode(TRACE) == true);
    REQUIRE(hasReviewed == true);
    CHECK(document.GetRevision() == revision + 1);
    const RenderGraphSnapshot after = document.CaptureRecoverySnapshot(RenderGraphSource::Draft);
    CHECK(document.GetDraft(GENERATE).contains("GenerateRayResources resources") == true);
    CHECK(document.GetDraft(LIBRARY).contains("ShaderReadWrite") == true);
    CHECK(ReadFile(QDir(fixture.Package).filePath(GENERATE)) == before.Files.value(GENERATE));
    workspace.Undo();
    CHECK(document.CaptureRecoverySnapshot(RenderGraphSource::Draft) == before);
    workspace.Redo();
    CHECK(document.CaptureRecoverySnapshot(RenderGraphSource::Draft) == after);
    REQUIRE(workspace.Save() == true);
    RenderGraphDocument reopened;
    REQUIRE(reopened.Load(fixture.Package, ROOT_GRAPH) == RenderGraphDocumentStatus::Ok);
    CHECK(reopened.GetDraft(GENERATE) == after.Files.value(GENERATE));
    CHECK(reopened.GetDraft(LIBRARY) == after.Files.value(LIBRARY));
}

TEST_CASE("RW3 adds and wires a compute pass through the canvas with Properties hidden", "[editor][render-graph][rw3]")
{
    Fixture fixture;
    RendererWorkspace& workspace = fixture.Workspace;
    RenderGraphCanvas& canvas = workspace.GetCanvas();
    QWidget* propertiesOrNull = workspace.findChild<QWidget*>(QStringLiteral("renderGraphProperties"));
    REQUIRE(propertiesOrNull != nullptr);
    propertiesOrNull->hide();
    QComboBox* kindsOrNull = workspace.findChild<QComboBox*>(QStringLiteral("renderGraphNewKind"));
    QPushButton* addOrNull = workspace.findChild<QPushButton*>(QStringLiteral("renderGraphAddNode"));
    REQUIRE(kindsOrNull != nullptr);
    REQUIRE(addOrNull != nullptr);
    kindsOrNull->setCurrentText(QStringLiteral("ComputePipeline"));
    addOrNull->click();
    const QString pass = QStringLiteral("computepipeline");
    const QString occupied = QDir(fixture.Package).filePath(QStringLiteral("computepipeline_shader.lusl"));
    WriteFile(occupied, QByteArrayLiteral("// external source"));
    QTimer::singleShot(0, &workspace, []() {
        QDialog* detailsOrNull = qobject_cast<QDialog*>(QApplication::activeModalWidget());
        REQUIRE(detailsOrNull != nullptr);
        for (const QString& part : {QStringLiteral("inputs"), QStringLiteral("outputs"), QStringLiteral("shaders")})
        {
            QPushButton* addRowOrNull =
                detailsOrNull->findChild<QPushButton*>(QStringLiteral("renderGraphAdd_") + part);
            REQUIRE(addRowOrNull != nullptr);
            addRowOrNull->click();
        }
        detailsOrNull->accept();
    });
    REQUIRE(canvas.ActivateNode(pass) == true);
    const QString input = pass + QStringLiteral(".input");
    const QString resource = pass + QStringLiteral(".resource");
    REQUIRE(canvas.RequestLink(QStringLiteral("transport.color"), input) == true);
    REQUIRE(canvas.RequestLink(QStringLiteral("color.texture"), resource) == true);
    REQUIRE(canvas.RequestShaderStage(pass, QStringLiteral("shader")) == true);
    const RenderGraphShaderTarget created = workspace.GetShaderTarget();
    REQUIRE(created.Node == pass);
    REQUIRE(created.Program.isEmpty() == false);
    CHECK(workspace.GetDocument().GetDraft(created.Source).contains("ShaderMain") == true);
    CHECK(propertiesOrNull->isHidden() == true);
    const QByteArray manifest = workspace.GetDocument().GetDraft(MANIFEST);
    Q_EMIT canvas.ShaderBindingRequested(resource, true, created.Slot);
    QComboBox* bindingsOrNull = fixture.Code.findChild<QComboBox*>(QStringLiteral("shaderApiBindings"));
    REQUIRE(bindingsOrNull != nullptr);
    CHECK(bindingsOrNull->currentData().toString() == resource);
    CHECK(bindingsOrNull->count() == 3);
    CHECK(workspace.GetDocument().GetDraft(MANIFEST) == manifest);
    CHECK(created.Source != QStringLiteral("computepipeline_shader.lusl"));
    CHECK(ReadFile(occupied) == QByteArrayLiteral("// external source"));

    // A different pass can explicitly reuse the first assignment.
    kindsOrNull->setCurrentText(QStringLiteral("ComputePipeline"));
    addOrNull->click();
    const QString second = QStringLiteral("computepipeline2");
    QTimer::singleShot(0, &workspace, [&]() {
        QDialog* detailsOrNull = qobject_cast<QDialog*>(QApplication::activeModalWidget());
        REQUIRE(detailsOrNull != nullptr);
        QPushButton* addStageOrNull = detailsOrNull->findChild<QPushButton*>(QStringLiteral("renderGraphAdd_shaders"));
        REQUIRE(addStageOrNull != nullptr);
        addStageOrNull->click();
        QTableWidget* rowsOrNull = detailsOrNull->findChild<QTableWidget*>(QStringLiteral("shaders"));
        REQUIRE(rowsOrNull != nullptr);
        REQUIRE(rowsOrNull->rowCount() == 1);
        rowsOrNull->item(0, 2)->setText(created.Program);
        detailsOrNull->accept();
    });
    REQUIRE(canvas.ActivateNode(second) == true);
    REQUIRE(canvas.RequestShaderStage(second, QStringLiteral("shader")) == true);
    CHECK(workspace.GetShaderTarget().Node == second);
    CHECK(workspace.GetShaderTarget().Program == created.Program);
    CHECK(workspace.GetShaderTarget().Source == created.Source);
    CHECK(propertiesOrNull->isHidden() == true);
}

TEST_CASE("RW3 Details opens and keeps its edits while an external source conflict waits",
          "[editor][render-graph][rw3]")
{
    Fixture fixture;
    RendererWorkspace& workspace = fixture.Workspace;
    RenderGraphCanvas& canvas = workspace.GetCanvas();
    QWidget* propertiesOrNull = workspace.findChild<QWidget*>(QStringLiteral("renderGraphProperties"));
    REQUIRE(propertiesOrNull != nullptr);
    propertiesOrNull->hide();
    const QString pass = AddComputePass(workspace);
    // Another program changed the graph file itself, so the draft and the disk both hold edits of one file.
    const QString external = QDir(fixture.Package).filePath(ROOT_GRAPH);
    const QByteArray bytes = ReadFile(external) + '\n';
    // The source watch makes this call 250 ms after a file event, from whichever event loop then runs: before the
    // user opens Details, or while Details is open.
    const auto notice = [&]() {
        WriteFile(external, bytes);
        CHECK(workspace.ReloadSourcesFromDisk() == false);
        CHECK(workspace.GetRenderProblem().contains(QStringLiteral("External sources changed")) == true);
    };
    SECTION("found before Details opens")
    {
        notice();
        CHECK(CanOpenDetailsFromMenu(canvas, pass) == true);
        CHECK(AddStageInDetails(workspace, pass) == true);
    }
    SECTION("found while Details is open")
    {
        CHECK(AddStageInDetails(workspace, pass, notice) == true);
    }
    CHECK(canvas.RequestShaderStage(pass, QStringLiteral("shader")) == true);
    CHECK(workspace.GetShaderTarget().Node == pass);
    // The conflict still protects both sides: Save refuses, and replaces neither the draft nor the file.
    const QByteArray draft = workspace.GetDocument().GetDraft(ROOT_GRAPH);
    CHECK(workspace.Save() == false);
    CHECK(workspace.GetDocument().GetDraft(ROOT_GRAPH) == draft);
    CHECK(ReadFile(external) == bytes);
}

TEST_CASE("RW3 Details opens and keeps its edits while a graph job runs", "[editor][render-graph][rw3]")
{
    QTemporaryDir tooling;
    const QDir python(QDir(tooling.path()).filePath(QStringLiteral("scripts/python/ludus_tools")));
    WriteFile(python.filePath(QStringLiteral("render_graph.py")), {});
    // A job that runs until the test cancels it.
    WriteFile(python.filePath(QStringLiteral("__main__.py")),
              QByteArrayLiteral("import time\nwhile True:\n    time.sleep(0.01)\n"));
    QTemporaryDir project;
    const QString package = MakePackage(project);
    CodeEditorArea code;
    RendererWorkspace workspace({QString::fromUtf8(LUDUS_TEST_PYTHON), {}, tooling.path()});
    workspace.SetCodeEditorArea(code);
    workspace.SetProject(project.path(), 1);
    REQUIRE(workspace.OpenGraph(QDir(package).filePath(ROOT_GRAPH)) == true);
    workspace.SetLivePreview(false);
    const QString pass = AddComputePass(workspace);
    REQUIRE(workspace.Validate() == true);
    REQUIRE(workspace.IsJobActive() == true);
    CHECK(CanOpenDetailsFromMenu(workspace.GetCanvas(), pass) == true);
    CHECK(AddStageInDetails(workspace, pass) == true);
    CHECK(workspace.IsJobActive() == true);
    CHECK(workspace.GetCanvas().RequestShaderStage(pass, QStringLiteral("shader")) == true);
    workspace.CancelJob();
}

TEST_CASE("RW3 Details closes when an external change removes its node", "[editor][render-graph][rw3]")
{
    Fixture fixture;
    RendererWorkspace& workspace = fixture.Workspace;
    RenderGraphCanvas& canvas = workspace.GetCanvas();
    const QString pass = AddComputePass(workspace);
    const QByteArray withoutPass = ReadFile(QDir(fixture.Package).filePath(ROOT_GRAPH));
    REQUIRE(workspace.Save() == true);
    bool isClosed = false;
    QObject scope;
    QTimer::singleShot(0, &scope, [&]() {
        QDialog* detailsOrNull = qobject_cast<QDialog*>(QApplication::activeModalWidget());
        REQUIRE(detailsOrNull != nullptr);
        WriteFile(QDir(fixture.Package).filePath(ROOT_GRAPH), withoutPass);
        CHECK(workspace.ReloadSourcesFromDisk() == true);
        isClosed = detailsOrNull->isHidden();
        detailsOrNull->reject();
    });
    REQUIRE(canvas.ActivateNode(pass) == true);
    CHECK(isClosed == true);
    CHECK(canvas.RequestShaderStage(pass, QStringLiteral("shader")) == false);
}

TEST_CASE("shader Code tab keeps its header controls readable at narrow widths", "[editor][render-graph][code-header]")
{
    Fixture fixture;
    REQUIRE(fixture.Workspace.OpenGraphSource(GENERATE) == true);
    CodeDocumentTab* tabOrNull = fixture.Code.GetActiveTabOrNull();
    REQUIRE(tabOrNull != nullptr);
    QWidget* controlsOrNull = tabOrNull->findChild<QWidget*>(QStringLiteral("renderGraphShaderTabControls"));
    REQUIRE(controlsOrNull != nullptr);
    QToolButton* toolsOrNull = tabOrNull->findChild<QToolButton*>(QStringLiteral("renderingWorkspaceShaderTools"));
    REQUIRE(toolsOrNull != nullptr);
    REQUIRE(toolsOrNull->menu() != nullptr);

    constexpr int32 WIDTH_WIDE = 1600;
    constexpr int32 WIDTH_REPORTED = 768;
    constexpr int32 WIDTH_NARROW = 560;
    constexpr int32 WIDTH_VERY_NARROW = 320;
    constexpr int32 HEIGHT = 600;
    fixture.Code.resize(WIDTH_WIDE, HEIGHT);
    fixture.Code.show();
    QCoreApplication::processEvents();
    QCoreApplication::processEvents();
    CHECK(toolsOrNull->isVisible() == false);
    const QList<QAbstractButton*> buttons = controlsOrNull->findChildren<QAbstractButton*>();
    for (QAbstractButton* button : buttons)
    {
        if (button != toolsOrNull && qobject_cast<QPushButton*>(button) != nullptr)
        {
            CHECK(button->isVisible() == true);
        }
    }

    for (const int32 width : {WIDTH_REPORTED, WIDTH_NARROW, WIDTH_VERY_NARROW})
    {
        CAPTURE(width);
        fixture.Code.resize(width, HEIGHT);
        QCoreApplication::processEvents();
        QCoreApplication::processEvents();
        fixture.Code.grab();
        CHECK(toolsOrNull->isVisible() == true);

        QList<QRect> rectangles;
        const QList<QWidget*> children = controlsOrNull->findChildren<QWidget*>();
        for (QWidget* child : children)
        {
            const bool isControl = qobject_cast<QAbstractButton*>(child) != nullptr ||
                                   qobject_cast<QComboBox*>(child) != nullptr ||
                                   child->objectName() == QStringLiteral("shaderProgramContextLabel");
            if (isControl == false || child->isVisible() == false)
            {
                continue;
            }
            INFO(child->objectName().toStdString());
            const QRect rectangle(child->mapTo(controlsOrNull, QPoint(0, 0)), child->size());
            CHECK(controlsOrNull->rect().contains(rectangle) == true);
            if (qobject_cast<QComboBox*>(child) == nullptr)
            {
                CHECK(child->width() >= child->sizeHint().width());
            }
            for (const QRect& other : rectangles)
            {
                CHECK(rectangle.intersects(other) == false);
            }
            rectangles.append(rectangle);
        }
        // Every action remains available through the menu.
        qsizetype actionCount = 0;
        for (QAbstractButton* button : buttons)
        {
            QPushButton* pushOrNull = qobject_cast<QPushButton*>(button);
            if (pushOrNull == nullptr)
            {
                continue;
            }
            for (QAction* action : toolsOrNull->menu()->actions())
            {
                if (action->text() == pushOrNull->text())
                {
                    ++actionCount;
                    break;
                }
            }
        }
        constexpr qsizetype EXPECTED_ACTIONS = 6;
        CHECK(actionCount == EXPECTED_ACTIONS);
        // The editing area begins below every header control.
        const QPoint controlsBottom = controlsOrNull->mapTo(tabOrNull, QPoint(0, controlsOrNull->height()));
        const QPoint editorTop = tabOrNull->GetEditor().viewport()->mapTo(tabOrNull, QPoint(0, 0));
        CHECK(editorTop.y() >= controlsBottom.y());
    }

    fixture.Code.resize(WIDTH_WIDE, HEIGHT);
    QCoreApplication::processEvents();
    QCoreApplication::processEvents();
    CHECK(toolsOrNull->isVisible() == false);
    for (QAbstractButton* button : buttons)
    {
        if (qobject_cast<QPushButton*>(button) != nullptr)
        {
            CHECK(button->isVisible() == true);
        }
    }
}
