#include "filesystem_fixture.h"
#include "focus_fixture.h"

#include "internal/code_conflict_banner.h"
#include "internal/code_document_tab.h"
#include "internal/code_editor.h"
#include "internal/code_editor_area.h"
#include "internal/code_formatter.h"
#include "internal/code_keymap.h"
#include "internal/code_multi_cursor.h"
#include "internal/code_navigation.h"
#include "internal/error_list.h"
#include "internal/render_graph_diagnostics.h"
#include "internal/renderer_workspace.h"

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <QAction>
#include <QByteArray>
#include <QComboBox>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QMenu>
#include <QPushButton>
#include <QSettings>
#include <QSignalSpy>
#include <QString>
#include <QStringList>
#include <QTabWidget>
#include <QTemporaryDir>
#include <QTest>
#include <QTextCursor>

using namespace ludus::editor;

namespace
{
QString MakeSourcePackage(const QTemporaryDir& project, const QString& name)
{
    const QString package = project.filePath(QStringLiteral("graphs/") + name);
    const QDir fixture(QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT "/tests/sdk_consumer/rg2/offscreen"));
    for (const QString& file : {QStringLiteral("main.lurender.json"),
                                QStringLiteral("rasterize.lurender.json"),
                                QStringLiteral("main.lushader.json.in"),
                                QStringLiteral("main_shaders/geometry.slang"),
                                QStringLiteral("main_shaders/color.slang"),
                                QStringLiteral("main_shaders/depth.slang")})
    {
        QFile input(fixture.filePath(file));
        REQUIRE(input.open(QIODevice::ReadOnly) == true);
        QByteArray bytes = input.readAll();
        bytes.replace("@RG2_TEST_PROFILES@", "[\"metal\"]");
        const QString destination =
            QDir(package).filePath(file.endsWith(QStringLiteral(".in")) == true ? file.chopped(3) : file);
        REQUIRE(QDir().mkpath(QFileInfo(destination).absolutePath()) == true);
        QFile output(destination);
        REQUIRE(output.open(QIODevice::WriteOnly) == true);
        REQUIRE(output.write(bytes) == bytes.size());
    }
    return QDir(package).filePath(QStringLiteral("main.lurender.json"));
}

/// The SampleKnife statement of docs/architecture/shader-formatting.md after a non-ASCII comment.
const QString KNIFE_FILE = QStringLiteral("main_shaders/knife.luslh");
const QString KNIFE = QStringLiteral("// 日本 😀\r\nvoid Generate()\r\n{\r\n"
                                     "    const bool hasValidSensorFootprint = TryComputeSensorFootprint(\r\n"
                                     "        launch, float32x2(0), extent,\r\n"
                                     "        out visibleSensorMinWorld, out visibleSensorMaxWorld, "
                                     "out visibleSensorAreaWorld);\r\n"
                                     "  next=1;\r\n}\r\n");

[[nodiscard]] QString MakeKnifePackage(const QTemporaryDir& project)
{
    const QString graph = MakeSourcePackage(project, QStringLiteral("Knife"));
    QFile output(QFileInfo(graph).dir().filePath(KNIFE_FILE));
    REQUIRE(output.open(QIODevice::WriteOnly) == true);
    REQUIRE(output.write(KNIFE.toUtf8()) == KNIFE.toUtf8().size());
    return graph;
}

/// Press the shortcut at a caret in the SampleKnife statement, then Undo and Redo, in a real view.
void CheckKnifeJourney(RendererWorkspace& inoutWorkspace, CodeEditor& inoutEditor)
{
    const QString token = QStringLiteral("visibleSensorAreaWorld");
    const auto getDraft = [&inoutWorkspace]() {
        return QString::fromUtf8(inoutWorkspace.GetDocument().GetDraft(KNIFE_FILE));
    };
    const auto place = [&inoutEditor](const QString& name) {
        return static_cast<ludus::foundation::int32>(inoutEditor.toPlainText().indexOf(name));
    };
    // The caret and a second cursor in another statement stay at the start of their tokens.
    const auto checkCursors = [&inoutEditor, &place, &token]() {
        CHECK(inoutEditor.textCursor().position() == place(token));
        CHECK(inoutEditor.textCursor().hasSelection() == false);
        REQUIRE(inoutEditor.GetMultiCursor().GetSecondaryCursors().size() == 1);
        CHECK(inoutEditor.GetMultiCursor().GetSecondaryCursors().first().Caret == place(QStringLiteral("next")));
    };
    ludus::editor::tests::SettleFocus(inoutEditor);
    REQUIRE(getDraft() == KNIFE);
    QTextCursor cursor(inoutEditor.document());
    cursor.setPosition(place(token));
    inoutEditor.setTextCursor(cursor);
    const ludus::foundation::int32 next = place(QStringLiteral("next"));
    inoutEditor.GetMultiCursor().AdoptSecondaryCursors({{next, next}});
    checkCursors();
    QTest::keyClick(&inoutEditor, Qt::Key_F, Qt::AltModifier | Qt::ShiftModifier);
    const QString formatted = getDraft();
    CHECK(formatted.contains(QStringLiteral("(launch, float32x2(0), extent,\r\n")) == true);
    CHECK(formatted.contains(QStringLiteral("\r\n    next = 1;\r\n}\r\n")) == true);
    CHECK(formatted.count(QStringLiteral("\r\n")) == formatted.count(QLatin1Char('\n')));
    checkCursors();
    inoutEditor.Undo();
    CHECK(getDraft() == KNIFE);
    checkCursors();
    inoutEditor.Redo();
    CHECK(getDraft() == formatted);
    checkCursors();
    inoutEditor.Undo();
    REQUIRE(getDraft() == KNIFE);

    // A reversed selection inside the statement changes nothing until its repair is chosen.
    const ludus::foundation::int32 extent = place(QStringLiteral("extent"));
    cursor.setPosition(extent + 6);
    cursor.setPosition(extent - 3, QTextCursor::KeepAnchor);
    inoutEditor.GetMultiCursor().AdoptSecondaryCursors({});
    inoutEditor.setTextCursor(cursor);
    QTest::keyClick(&inoutEditor, Qt::Key_F, Qt::AltModifier | Qt::ShiftModifier);
    CHECK(getDraft() == KNIFE);
    QMenu* menuOrNull = inoutEditor.findChild<QMenu*>(QStringLiteral("codeEditorFormatRepair"));
    REQUIRE(menuOrNull != nullptr);
    QTest::keyClick(menuOrNull, Qt::Key_Return);
    CHECK(getDraft().contains(QStringLiteral("(launch, float32x2(0), extent,\r\n")) == true);
    CHECK(getDraft().contains(QStringLiteral("\r\n  next=1;\r\n")) == true);
    CHECK(inoutEditor.textCursor().selectedText().startsWith(QStringLiteral("const bool")) == true);
    inoutEditor.Undo();
    CHECK(getDraft() == KNIFE);
}
} // namespace

TEST_CASE("Source view preferences restore the graph and shader without serializing draft text",
          "[editor][code-viewport]")
{
    QTemporaryDir project;
    REQUIRE(project.isValid() == true);
    const QString graph = MakeSourcePackage(project, QStringLiteral("A"));
    RendererWorkspace workspace(ToolingPaths{});
    workspace.SetProject(project.path(), 1);
    REQUIRE(workspace.OpenGraph(graph) == true);
    REQUIRE(workspace.ShowSourceView() == true);
    workspace.show();
    QComboBox* filesOrNull = workspace.findChild<QComboBox*>(QStringLiteral("renderGraphSourceFile"));
    CodeEditor* sourceOrNull = workspace.findChild<CodeEditor*>(QStringLiteral("renderGraphSource"));
    REQUIRE(filesOrNull != nullptr);
    REQUIRE(sourceOrNull != nullptr);
    const QString file = QStringLiteral("main_shaders/depth.slang");
    filesOrNull->setCurrentText(file);
    const QByteArray saved = workspace.GetDocument().GetDraft(file);
    QTest::keyClicks(sourceOrNull, QStringLiteral("// unsaved marker"));
    REQUIRE(workspace.IsDirty() == true);
    const QByteArray draft = workspace.GetDocument().GetDraft(file);
    REQUIRE(draft != saved);
    const QJsonObject state = workspace.GetSourceViewState();
    CHECK(QJsonDocument(state).toJson().contains("unsaved marker") == false);
    REQUIRE(workspace.RestoreSourceViewState(state) == true);
    CHECK(workspace.GetDocument().GetDraft(file) == draft);
    CHECK(filesOrNull->currentText() == file);
    RendererWorkspace reopened(ToolingPaths{});
    reopened.SetProject(project.path(), 1);
    REQUIRE(reopened.RestoreSourceViewState(state) == true);
    CHECK(reopened.GetSourceViewState() == state);
    CHECK(reopened.GetDocument().GetDraft(file) == saved);
    CHECK(reopened.IsDirty() == false);
    QFile disk(QDir(QFileInfo(graph).absolutePath()).filePath(file));
    REQUIRE(disk.open(QIODevice::ReadOnly) == true);
    CHECK(disk.readAll() == saved);
}

TEST_CASE("Invalid source view preferences and dirty graph replacement preserve the accepted draft",
          "[editor][code-viewport]")
{
    QTemporaryDir project;
    REQUIRE(project.isValid() == true);
    const QString graph = MakeSourcePackage(project, QStringLiteral("A"));
    static_cast<void>(MakeSourcePackage(project, QStringLiteral("B")));
    RendererWorkspace workspace(ToolingPaths{});
    workspace.SetProject(project.path(), 1);
    REQUIRE(workspace.OpenGraph(graph) == true);
    REQUIRE(workspace.ShowSourceView() == true);
    workspace.show();
    CodeEditor* sourceOrNull = workspace.findChild<CodeEditor*>(QStringLiteral("renderGraphSource"));
    REQUIRE(sourceOrNull != nullptr);
    QTest::keyClicks(sourceOrNull, QStringLiteral("// retained marker"));
    REQUIRE(workspace.IsDirty() == true);
    const QJsonObject state = workspace.GetSourceViewState();
    const QString file = state.value(QStringLiteral("source")).toString();
    const QByteArray draft = workspace.GetDocument().GetDraft(file);
    for (const QString& path : {QStringLiteral("../outside/main.lurender.json"),
                                graph,
                                QStringLiteral("graphs/Missing/main.lurender.json"),
                                QStringLiteral("graphs/B/main.lurender.json")})
    {
        QJsonObject invalid = state;
        invalid.insert(QStringLiteral("graph"), path);
        CHECK(workspace.RestoreSourceViewState(invalid) == false);
        CHECK(workspace.GetSourceViewState() == state);
        CHECK(workspace.GetDocument().GetDraft(file) == draft);
    }
    QJsonObject invalid = state;
    invalid.insert(QStringLiteral("view"), 1000);
    CHECK(workspace.RestoreSourceViewState(invalid) == false);
    CHECK(workspace.RestoreSourceViewState({}) == false);
    CHECK(workspace.GetDocument().GetDraft(file) == draft);
}

TEST_CASE("Source preferences reject missing and escaping graphs before replacing a clean document",
          "[editor][code-viewport]")
{
    QTemporaryDir project;
    REQUIRE(project.isValid() == true);
    const QString graph = MakeSourcePackage(project, QStringLiteral("A"));
    QStringList invalidPaths{QStringLiteral("graphs/Missing/main.lurender.json")};
#if defined(Q_OS_UNIX)
    QTemporaryDir outside;
    REQUIRE(outside.isValid() == true);
    const QString outsideGraph = MakeSourcePackage(outside, QStringLiteral("Outside"));
    REQUIRE(CreateTestSymbolicLink(QFileInfo(outsideGraph).absolutePath(),
                                   project.filePath(QStringLiteral("escaped"))) == true);
    invalidPaths.append(QStringLiteral("escaped/main.lurender.json"));
#endif
    RendererWorkspace workspace(ToolingPaths{});
    workspace.SetProject(project.path(), 1);
    REQUIRE(workspace.OpenGraph(graph) == true);
    REQUIRE(workspace.ShowSourceView() == true);
    const QJsonObject state = workspace.GetSourceViewState();
    const QString file = state.value(QStringLiteral("source")).toString();
    const QByteArray source = workspace.GetDocument().GetDraft(file);
    for (const QString& path : invalidPaths)
    {
        QJsonObject invalid = state;
        invalid.insert(QStringLiteral("graph"), path);
        CHECK(workspace.RestoreSourceViewState(invalid) == false);
        CHECK(workspace.GetSourceViewState() == state);
        CHECK(workspace.GetDocument().GetDraft(file) == source);
        CHECK(workspace.IsDirty() == false);
    }
}

TEST_CASE("Workspace source navigation crosses package drafts and resets on document replacement",
          "[editor][code-navigation][source-navigation]")
{
    QTemporaryDir project;
    const QString graph = MakeSourcePackage(project, QStringLiteral("A"));
    RendererWorkspace workspace(ToolingPaths{});
    workspace.SetProject(project.path(), 1);
    REQUIRE(workspace.OpenGraph(graph) == true);
    REQUIRE(workspace.ShowSourceView() == true);
    QComboBox* filesOrNull = workspace.findChild<QComboBox*>(QStringLiteral("renderGraphSourceFile"));
    CodeEditor* sourceOrNull = workspace.findChild<CodeEditor*>(QStringLiteral("renderGraphSource"));
    REQUIRE(filesOrNull != nullptr);
    REQUIRE(sourceOrNull != nullptr);
    const QString first = QStringLiteral("main_shaders/color.slang");
    const QString second = QStringLiteral("main_shaders/depth.slang");
    filesOrNull->setCurrentText(first);
    QTest::keyClicks(sourceOrNull, QStringLiteral("// unsaved navigation marker"));
    QTest::keyClick(sourceOrNull, Qt::Key_Return);
    sourceOrNull->GoToLine(3);
    const QByteArray accepted = workspace.GetDocument().GetDraft(first);
    const ludus::foundation::uint64 revision = workspace.GetDocument().GetRevision();
    REQUIRE(sourceOrNull->GetNavigation().Navigate({second, second, {}, 0, 0, false}) == true);
    CHECK(filesOrNull->currentText() == second);
    sourceOrNull->GetNavigation().Back();
    CHECK(filesOrNull->currentText() == first);
    CHECK(sourceOrNull->textCursor().blockNumber() == 2);
    CHECK(workspace.GetDocument().GetDraft(first) == accepted);
    CHECK(workspace.GetDocument().GetRevision() == revision);
    workspace.SetProject(project.path(), 2);
    const QString current = filesOrNull->currentText();
    sourceOrNull->GetNavigation().Back();
    CHECK(filesOrNull->currentText() == current);
    CHECK(workspace.GetDocument().GetDraft(first) == accepted);
}

TEST_CASE("The Source view header is compact and the code editor gets most of the height",
          "[editor][code-viewport][usability]")
{
    QTemporaryDir project;
    REQUIRE(project.isValid() == true);
    const QString graph = MakeSourcePackage(project, QStringLiteral("A"));
    RendererWorkspace workspace(ToolingPaths{});
    workspace.SetProject(project.path(), 1);
    REQUIRE(workspace.OpenGraph(graph) == true);
    workspace.resize(1000, 640);
    workspace.show();
    QTest::qWait(50);
    QPushButton* editInterface = workspace.findChild<QPushButton*>(QStringLiteral("renderGraphEditInterface"));
    QPushButton* createSubgraph = workspace.findChild<QPushButton*>(QStringLiteral("renderGraphCreateSubgraph"));
    REQUIRE(editInterface != nullptr);
    REQUIRE(createSubgraph != nullptr);
    CHECK(editInterface->isVisible() == true);
    REQUIRE(workspace.ShowSourceView() == true);
    QTest::qWait(50);
    // Graph-structure commands step aside, and an idle recovery takes no row of its own.
    CHECK(editInterface->isVisible() == false);
    CHECK(createSubgraph->isVisible() == false);
    QWidget* recovery = workspace.findChild<QWidget*>(QStringLiteral("renderGraphRecovery"));
    REQUIRE(recovery != nullptr);
    QLabel* recoveryStatus = recovery->findChild<QLabel*>(QStringLiteral("renderGraphRecoveryStatus"));
    REQUIRE(recoveryStatus != nullptr);
    CHECK(recoveryStatus->isVisible() == false);
    CodeEditor* sourceOrNull = workspace.findChild<CodeEditor*>(QStringLiteral("renderGraphSource"));
    REQUIRE(sourceOrNull != nullptr);
    // The editor is most of the document: at least half of the workspace's height, and many lines tall.
    const int lineHeight = sourceOrNull->fontMetrics().lineSpacing();
    CHECK(sourceOrNull->height() >= workspace.height() / 2);
    CHECK(sourceOrNull->height() / lineHeight >= 10);
    // The status lines are under the editor, not above it.
    QLabel* status = workspace.findChild<QLabel*>(QStringLiteral("renderGraphSourceStatus"));
    QLabel* assistance = workspace.findChild<QLabel*>(QStringLiteral("shaderAssistanceStatus"));
    REQUIRE(status != nullptr);
    REQUIRE(assistance != nullptr);
    const int editorBottom = sourceOrNull->mapTo(&workspace, QPoint(0, sourceOrNull->height())).y();
    CHECK(status->mapTo(&workspace, QPoint(0, 0)).y() >= editorBottom);
    CHECK(assistance->mapTo(&workspace, QPoint(0, 0)).y() >= editorBottom);
    // The source state, the shader assistance and the graph status share one status row under the code.
    REQUIRE(status->parentWidget() != nullptr);
    CHECK(status->parentWidget()->objectName() == QStringLiteral("renderGraphStatusRow"));
    CHECK(assistance->parentWidget() == status->parentWidget());
    if (assistance->isVisible() == true)
    {
        CHECK(status->mapTo(&workspace, QPoint(0, 0)).y() == assistance->mapTo(&workspace, QPoint(0, 0)).y());
    }
    // The outline is a compact button, never a full-width bar above the code.
    QWidget* outlineOrNull = sourceOrNull->findChild<QWidget*>(QStringLiteral("codeSyntaxOutline"));
    if (outlineOrNull != nullptr && outlineOrNull->isVisible() == true)
    {
        CHECK(outlineOrNull->width() <= outlineOrNull->sizeHint().width());
    }
    // The graph views bring the commands back.
    QTabWidget* views = workspace.findChild<QTabWidget*>(QStringLiteral("renderGraphViews"));
    REQUIRE(views != nullptr);
    views->setCurrentIndex(0);
    CHECK(editInterface->isVisible() == true);
    CHECK(createSubgraph->isVisible() == true);
}

TEST_CASE("Graph Source follows the exact mismatch snapshot through repair, undo and save",
          "[editor][render-graph][source-provenance]")
{
    QTemporaryDir project;
    REQUIRE(project.isValid() == true);
    const QString graph = MakeSourcePackage(project, QStringLiteral("A"));
    QFile fixture(
        QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT "/apps/editor/tests/fixtures/source-provenance.lurender.json"));
    REQUIRE(fixture.open(QIODevice::ReadOnly) == true);
    const QByteArray broken = fixture.readAll();
    QFile disk(graph);
    REQUIRE(disk.open(QIODevice::WriteOnly | QIODevice::Truncate) == true);
    REQUIRE(disk.write(broken) == broken.size());
    disk.close();
    RendererWorkspace workspace({QString::fromUtf8(LUDUS_TEST_PYTHON), {}, QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT)});
    workspace.SetProject(project.path(), 1);
    REQUIRE(workspace.OpenGraph(graph) == true);
    workspace.SetLivePreview(false);
    constexpr ludus::foundation::int32 VALIDATION_TIMEOUT_MILLISECONDS = 30000;
    QSignalSpy finished(&workspace, &RendererWorkspace::JobFinished);
    REQUIRE(workspace.Validate() == true);
    REQUIRE(finished.wait(VALIDATION_TIMEOUT_MILLISECONDS) == true);
    const RenderGraphJobResult failed = workspace.GetLastResult();
    REQUIRE(failed.Code == QStringLiteral("RenderGraphTypeMismatch"));
    const QList<ErrorListEntry> entries = MakeRenderGraphErrorEntries(failed);
    REQUIRE(entries.size() == 1);
    REQUIRE(entries.first().SourceProvenance.Sites.size() == 2);
    const QJsonArray sites = failed.GetDiagnostic(0).value(QStringLiteral("sites")).toArray();
    REQUIRE(sites.size() == 2);
    for (const ErrorListSourceSite& destination : entries.first().SourceProvenance.Sites)
    {
        REQUIRE(workspace.ActivateDiagnosticSite(entries.first().SourceProvenance.Request,
                                                 destination.Row,
                                                 destination.Site) == true);
        const QJsonObject site = sites.at(destination.Site).toObject();
        CHECK(workspace.GetSourceLine() == site.value(QStringLiteral("line")).toInt());
        CHECK(workspace.GetSourceColumn() == site.value(QStringLiteral("column")).toInt());
    }
    REQUIRE(workspace.ActivateDiagnosticSite(entries.first().SourceProvenance.Request, 0, 0) == true);
    CodeEditor* editorOrNull = workspace.findChild<CodeEditor*>(QStringLiteral("renderGraphSource"));
    REQUIRE(editorOrNull != nullptr);
    QTextCursor cursor = editorOrNull->textCursor();
    const QString oldValue = QStringLiteral("\"camera.view\"");
    REQUIRE(cursor.movePosition(QTextCursor::NextCharacter,
                                QTextCursor::KeepAnchor,
                                static_cast<ludus::foundation::int32>(oldValue.size())) == true);
    REQUIRE(cursor.selectedText() == oldValue);
    cursor.insertText(QStringLiteral("\"scene.scene\""));
    QByteArray repaired = broken;
    const QJsonObject producer = sites.first().toObject();
    repaired.replace(producer.value(QStringLiteral("byteOffset")).toInt(),
                     producer.value(QStringLiteral("byteLength")).toInt(),
                     QByteArrayLiteral("\"scene.scene\""));
    const QString file = QFileInfo(graph).fileName();
    REQUIRE(workspace.GetDocument().GetDraft(file) == repaired);
    CHECK(workspace.ActivateDiagnosticSite(entries.first().SourceProvenance.Request, 0, 0) == false);
    workspace.Undo();
    REQUIRE(workspace.GetDocument().GetDraft(file) == broken);
    CHECK(workspace.ActivateDiagnosticSite(entries.first().SourceProvenance.Request, 0, 0) == false);
    workspace.Redo();
    REQUIRE(workspace.GetDocument().GetDraft(file) == repaired);
    REQUIRE(workspace.Save() == true);
    REQUIRE(workspace.Validate() == true);
    REQUIRE(finished.wait(VALIDATION_TIMEOUT_MILLISECONDS) == true);
    REQUIRE(workspace.GetLastResult().IsSuccessful == true);
    CHECK(workspace.GetCanvas().GetDiagnostics().GetErrorCount() == 0);

    // A whitespace edit made after the immutable request was captured keeps the same semantic identity.
    const ludus::foundation::uint64 accepted = workspace.GetLastResult().Request.Request;
    REQUIRE(workspace.Validate() == true);
    REQUIRE(workspace.GetDocument().SetText(file, repaired + QByteArrayLiteral(" ")) == RenderGraphDocumentStatus::Ok);
    REQUIRE(finished.wait(VALIDATION_TIMEOUT_MILLISECONDS) == true);
    CHECK(workspace.GetLastResult().Request.Request == accepted);
    QComboBox* configurationOrNull = workspace.findChild<QComboBox*>(QStringLiteral("renderGraphConfiguration"));
    REQUIRE(configurationOrNull != nullptr);
    REQUIRE(workspace.Validate() == true);
    configurationOrNull->setCurrentText(QStringLiteral("Alternate"));
    REQUIRE(configurationOrNull->currentText() == QStringLiteral("Alternate"));
    REQUIRE(finished.wait(VALIDATION_TIMEOUT_MILLISECONDS) == true);
    CHECK(workspace.GetLastResult().Request.Request == accepted);
    RendererWorkspace reopened(ToolingPaths{});
    reopened.SetProject(project.path(), 2);
    REQUIRE(reopened.OpenGraph(graph) == true);
    CHECK(reopened.GetDocument().GetDraft(file) == repaired);
}

TEST_CASE("Error List groups invalid port types and activates the selected occurrence",
          "[editor][render-graph][source-provenance]")
{
    RenderGraphJobResult result;
    result.Code = QStringLiteral("RenderGraphSchema");
    for (const QString& configuration : {QStringLiteral("First"), QStringLiteral("Second")})
    {
        const QJsonObject location{{QStringLiteral("source"), QStringLiteral("main.lurender.json")},
                                   {QStringLiteral("configuration"), configuration}};
        const QJsonObject site{
            {QStringLiteral("source"), QStringLiteral("main.lurender.json")},
            {QStringLiteral("path"), QStringLiteral("/configurations/%1/inputs/0/type").arg(result.Diagnostics.size())},
            {QStringLiteral("line"), 1},
            {QStringLiteral("column"), 2}};
        result.Diagnostics.append(QJsonObject{{QStringLiteral("code"), result.Code},
                                              {QStringLiteral("severity"), QStringLiteral("error")},
                                              {QStringLiteral("group"), QStringLiteral("inputs[].type")},
                                              {QStringLiteral("location"), location},
                                              {QStringLiteral("sites"), QJsonArray{site}}});
    }
    ErrorList list;
    list.ReplaceEntries(ErrorListProducer::RenderGraph, MakeRenderGraphErrorEntries(result));
    REQUIRE(list.GetVisibleCount() == 1);
    CHECK(list.GetCount(ErrorListSeverity::Error) == 2);
    QMenu* menuOrNull = list.findChild<QMenu*>();
    REQUIRE(menuOrNull != nullptr);
    REQUIRE(menuOrNull->actions().size() == 2);
    CHECK(menuOrNull->actions().last()->text().contains(QStringLiteral("Second")) == true);
    ludus::foundation::int32 selected = -1;
    QObject::connect(&list, &ErrorList::EntryActivated, &list, [&selected](const ErrorListEntry& entry) {
        selected = entry.SourceIndex;
    });
    menuOrNull->actions().last()->trigger();
    CHECK(selected == 1);
    result.Diagnostics.removeFirst();
    list.ReplaceEntries(ErrorListProducer::RenderGraph, MakeRenderGraphErrorEntries(result));
    CHECK(list.GetCount(ErrorListSeverity::Error) == 1);
    REQUIRE(list.GetEntries().first().SourceProvenance.Sites.size() == 1);
    CHECK(list.GetEntries().first().SourceProvenance.Sites.first().Label.contains(QStringLiteral("Second")) == true);

    QJsonObject first = result.Diagnostics.first().toObject();
    first.remove(QStringLiteral("group"));
    QJsonObject second = first;
    QJsonObject otherSite = first.value(QStringLiteral("sites")).toArray().first().toObject();
    otherSite.insert(QStringLiteral("path"), QStringLiteral("/configurations/1/inputs/1/type"));
    second.insert(QStringLiteral("sites"), QJsonArray{otherSite});
    result.Diagnostics = QJsonArray{first, second};
    list.ReplaceEntries(ErrorListProducer::RenderGraph, MakeRenderGraphErrorEntries(result));
    REQUIRE(list.GetVisibleCount() == 2);
    CHECK(list.GetEntries().last().SourceProvenance.Sites.first().Row == 1);
}

TEST_CASE("Format Selection or Statement keeps cursors in the source view and shader tabs",
          "[editor][render-graph][lusl][format-selection]")
{
    const CodeKeymapProfile profile = GENERATE(CodeKeymapProfile::Ludus, CodeKeymapProfile::VsCode);
    const bool isShaderTab = GENERATE(false, true);
    CAPTURE(isShaderTab);
    CodeKeymap().SetActiveProfile(profile);
    QTemporaryDir project;
    REQUIRE(project.isValid() == true);
    const QString graph = MakeKnifePackage(project);
    CodeEditorArea area;
    RendererWorkspace workspace(ToolingPaths{});
    if (isShaderTab == true)
    {
        workspace.SetCodeEditorArea(area);
    }
    workspace.SetProject(project.path(), 1);
    workspace.SetLivePreview(false);
    REQUIRE(workspace.OpenGraph(graph) == true);
    if (isShaderTab == true)
    {
        REQUIRE(workspace.OpenGraphSource(KNIFE_FILE) == true);
        REQUIRE(area.GetActiveTabOrNull() != nullptr);
        area.resize(900, 500);
        area.show();
        CheckKnifeJourney(workspace, area.GetActiveTabOrNull()->GetEditor());
    }
    else
    {
        REQUIRE(workspace.ShowSourceView() == true);
        QComboBox* filesOrNull = workspace.findChild<QComboBox*>(QStringLiteral("renderGraphSourceFile"));
        CodeEditor* sourceOrNull = workspace.findChild<CodeEditor*>(QStringLiteral("renderGraphSource"));
        REQUIRE(filesOrNull != nullptr);
        REQUIRE(sourceOrNull != nullptr);
        workspace.resize(1200, 800);
        workspace.show();
        filesOrNull->setCurrentText(KNIFE_FILE);
        CheckKnifeJourney(workspace, *sourceOrNull);
        // Slang formats a selection too, wherever clang-format can run.
        filesOrNull->setCurrentText(QStringLiteral("main_shaders/color.slang"));
        const QAction* action = sourceOrNull->findChild<QAction*>(QStringLiteral("codeEditorFormatSelection"));
        REQUIRE(action != nullptr);
        CHECK(action->isEnabled() == CodeFormatter::IsAvailable());
    }
    QSettings().remove(QStringLiteral("codeEditor/keymapProfile"));
}

TEST_CASE("Formatting generated shader source leads to the editable file",
          "[editor][render-graph][lusl][format-selection]")
{
    QTemporaryDir project;
    REQUIRE(project.isValid() == true);
    const QString graph = MakeKnifePackage(project);
    CodeEditorArea area;
    RendererWorkspace workspace(ToolingPaths{});
    workspace.SetCodeEditorArea(area);
    workspace.SetProject(project.path(), 1);
    workspace.SetLivePreview(false);
    REQUIRE(workspace.OpenGraph(graph) == true);
    REQUIRE(workspace.OpenGraphSource(KNIFE_FILE) == true);
    const QString generated = QStringLiteral("a=1;\n");
    REQUIRE(area.GetActiveTabOrNull() != nullptr);
    REQUIRE(area.GetActiveTabOrNull()->GetEditor().GetNavigation().Navigate(
                {QStringLiteral("Wrapper"), KNIFE_FILE, generated, 0, 0, true}) == true);
    CodeDocumentTab* tabOrNull = area.GetActiveTabOrNull();
    REQUIRE(tabOrNull != nullptr);
    REQUIRE(tabOrNull->IsReadOnly() == true);
    area.resize(900, 500);
    area.show();
    ludus::editor::tests::SettleFocus(tabOrNull->GetEditor());
    QPushButton* ownerOrNull = tabOrNull->GetBanner().findChild<QPushButton*>(QStringLiteral("codeOpenOwner"));
    REQUIRE(ownerOrNull != nullptr);
    CHECK(ownerOrNull->isVisible() == false);
    QTest::keyClick(&tabOrNull->GetEditor(), Qt::Key_F, Qt::AltModifier | Qt::ShiftModifier);
    CHECK(tabOrNull->GetEditor().toPlainText() == generated);
    REQUIRE(ownerOrNull->isVisible() == true);
    CHECK(ownerOrNull->text() == QStringLiteral("Open ") + KNIFE_FILE);
    ownerOrNull->click();
    REQUIRE(area.GetActiveTabOrNull() != nullptr);
    CHECK(area.GetActiveTabOrNull()->GetPath() == KNIFE_FILE);
    CHECK(area.GetActiveTabOrNull()->IsReadOnly() == false);
}
