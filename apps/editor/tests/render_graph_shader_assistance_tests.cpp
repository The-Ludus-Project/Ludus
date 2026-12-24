#include "internal/code_assistance.h"
#include "internal/code_document_controller.h"
#include "internal/code_document_tab.h"
#include "internal/code_editor.h"
#include "internal/code_editor_area.h"
#include "internal/code_navigation.h"
#include "internal/code_workspace_edit_preview.h"
#include "internal/error_list.h"
#include "internal/render_graph_code_document.h"
#include "internal/render_graph_document.h"
#include "internal/render_graph_shader_assistance.h"
#include "internal/renderer_workspace.h"

#include <ludus/foundation/base/types.h>

#include <catch2/catch_test_macros.hpp>

#include <QAction>
#include <QByteArray>
#include <QComboBox>
#include <QCoreApplication>
#include <QDialogButtonBox>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QLabel>
#include <QLineEdit>
#include <QList>
#include <QMenu>
#include <QPair>
#include <QPushButton>
#include <QSignalSpy>
#include <QStringList>
#include <QTemporaryDir>
#include <QTest>
#include <QTextCursor>
#include <QTextDocument>

using namespace ludus::editor;

#if !defined(Q_OS_WASM)
namespace
{
/// Narrow enough that a long context name does not fit the field (pixels).
constexpr int NARROW_CONTEXT_WIDTH = 120;
/// How long a Python shader-context preparation may take (milliseconds).
constexpr int PREPARATION_WAIT_MILLISECONDS = 15000;

/// Copy the RG2 offscreen package into `temporary`/package, with `replacements` applied to the
/// manifest, and a helper directory holding the visibility buffer source. Returns the package.
QString MakeAssistancePackage(const QTemporaryDir& temporary, const QList<QPair<QByteArray, QByteArray>>& replacements)
{
    const QString package = temporary.filePath(QStringLiteral("package"));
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
        QByteArray data = input.readAll();
        data.replace("@RG2_TEST_PROFILES@", "[\"metal\"]");
        if (file.endsWith(QStringLiteral(".in")) == true)
        {
            for (const QPair<QByteArray, QByteArray>& replacement : replacements)
            {
                REQUIRE(data.contains(replacement.first) == true);
                data.replace(replacement.first, replacement.second);
            }
        }
        const QString destination =
            QDir(package).filePath(file.endsWith(QStringLiteral(".in")) == true ? file.chopped(3) : file);
        REQUIRE(QDir().mkpath(QFileInfo(destination).absolutePath()) == true);
        QFile output(destination);
        REQUIRE(output.open(QIODevice::WriteOnly) == true);
        REQUIRE(output.write(data) == data.size());
    }
    const QString helper = temporary.filePath(QStringLiteral("helper"));
    REQUIRE(QDir().mkpath(helper) == true);
    REQUIRE(QFile::copy(
                QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT "/modules/graphics/renderer/shaders/visibility_buffer.slang"),
                QDir(helper).filePath(QStringLiteral("visibility_buffer.slang"))) == true);
    REQUIRE(
        QFile::copy(QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT
                                   "/modules/graphics/renderer/include/ludus/graphics/renderer/scene_shader_layout.h"),
                    QDir(helper).filePath(QStringLiteral("scene_shader_layout.h"))) == true);
    return package;
}

void WriteSource(const QDir& package, const QString& file, const QByteArray& text)
{
    QFile output(package.filePath(file));
    REQUIRE(output.open(QIODevice::WriteOnly) == true);
    REQUIRE(output.write(text) == text.size());
}

RenderGraphBuildSettings MakeSettings(const QTemporaryDir& temporary)
{
    const QString helper = temporary.filePath(QStringLiteral("helper"));
    RenderGraphBuildSettings settings;
    settings.ShouldOverrideTools = true;
    settings.Tools.Helper = helper;
    settings.Tools.Compiler = QDir(helper).filePath(QStringLiteral("slangc"));
    return settings;
}
} // namespace

TEST_CASE("Shader context preparation sees the unsaved package and reports missing slangd locally",
          "[editor][render-graph][assistance]")
{
    QTemporaryDir temporary;
    REQUIRE(temporary.isValid() == true);
    const QString sourceFile = QStringLiteral("main_shaders/color.slang");
    const QString package = MakeAssistancePackage(temporary, {});
    RenderGraphDocument graph;
    REQUIRE(graph.Load(package, QStringLiteral("main.lurender.json")) == RenderGraphDocumentStatus::Ok);
    const QByteArray saved = graph.GetDraft(sourceFile);
    const QByteArray draft = saved + "\n// unsaved API request\n";
    REQUIRE(graph.SetText(sourceFile, draft) == RenderGraphDocumentStatus::Ok);
    RenderGraphCodeDocument host(graph);
    host.Bind(sourceFile, 1);
    CodeEditor editor;
    CodeDocumentController controller(editor);
    controller.Bind(&host);
    editor.SetLanguage(CodeLanguage::Slang);
    const ToolingPaths tooling{QString::fromUtf8(LUDUS_TEST_PYTHON), {}, QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT)};
    RenderGraphShaderAssistance assistance(graph, editor, controller, tooling);
    const RenderGraphBuildSettings settings = MakeSettings(temporary);
    assistance.Update(temporary.path(), 1, QStringLiteral("main.lushader.json"), sourceFile, settings);
    Q_EMIT editor.AssistanceRequested(false);
    // Cancel a captured request across a project epoch change before accepting
    // another result from the same unchanged source bytes.
    assistance.Update(temporary.path(), 2, QStringLiteral("main.lushader.json"), sourceFile, settings);
    host.Bind(sourceFile, 2);
    controller.Synchronize();
    RenderGraphJob* jobOrNull = assistance.findChild<RenderGraphJob*>();
    REQUIRE(jobOrNull != nullptr);
    REQUIRE(QTest::qWaitFor([jobOrNull]() { return jobOrNull->IsActive() == false; }, PREPARATION_WAIT_MILLISECONDS));
    QComboBox* contextsOrNull = assistance.findChild<QComboBox*>(QStringLiteral("shaderProgramContext"));
    REQUIRE(contextsOrNull != nullptr);
    REQUIRE(contextsOrNull->count() == 0);
    Q_EMIT editor.AssistanceRequested(false);
    QLabel* statusOrNull = assistance.findChild<QLabel*>(QStringLiteral("shaderAssistanceStatus"));
    REQUIRE(statusOrNull != nullptr);
    REQUIRE(QTest::qWaitFor([statusOrNull]() { return statusOrNull->text().contains(QStringLiteral("slangd")); },
                            PREPARATION_WAIT_MILLISECONDS));
    REQUIRE(contextsOrNull->count() > 0);
    REQUIRE(contextsOrNull->currentText().contains(QStringLiteral("Color")));
    // A name wider than the field reads from its start, not from its end ("uteWithNamedTextures1"), and the whole
    // name is in the tooltip.
    QLineEdit* fieldOrNull = contextsOrNull->lineEdit();
    REQUIRE(fieldOrNull != nullptr);
    CHECK(fieldOrNull->isReadOnly() == true);
    CHECK(contextsOrNull->toolTip().startsWith(contextsOrNull->currentText()) == true);
    contextsOrNull->setItemText(
        contextsOrNull->currentIndex(),
        QStringLiteral("ComputeWithNamedTextures1 \u00b7 RaoBlackwellMhSampler \u00b7 ComputeWithNamedTextures1"));
    contextsOrNull->resize(NARROW_CONTEXT_WIDTH, contextsOrNull->sizeHint().height());
    contextsOrNull->show();
    QTest::qWait(0);
    CHECK(fieldOrNull->cursorPosition() == 0);
    REQUIRE(contextsOrNull->toolTip().contains(QStringLiteral("main.lushader.json")));
    REQUIRE(graph.GetDraft(sourceFile) == draft);
    QFile disk(QDir(package).filePath(sourceFile));
    REQUIRE(disk.open(QIODevice::ReadOnly) == true);
    REQUIRE(disk.readAll() == saved);
}
TEST_CASE("Choosing a shader context from the status bar picker drops the previous context's preparation",
          "[editor][render-graph][assistance][rw3]")
{
    QTemporaryDir temporary;
    REQUIRE(temporary.isValid() == true);
    // Depth now compiles color.slang too, so the source has two program contexts.
    const QString package = MakeAssistancePackage(temporary,
                                                  {{QByteArrayLiteral("\"source\": \"main_shaders/depth.slang\""),
                                                    QByteArrayLiteral("\"source\": \"main_shaders/color.slang\"")}});
    const QString sourceFile = QStringLiteral("main_shaders/color.slang");
    RenderGraphDocument graph;
    REQUIRE(graph.Load(package, QStringLiteral("main.lurender.json")) == RenderGraphDocumentStatus::Ok);
    RenderGraphCodeDocument host(graph);
    host.Bind(sourceFile, 1);
    CodeEditor editor;
    CodeDocumentController controller(editor);
    controller.Bind(&host);
    editor.SetLanguage(CodeLanguage::Slang);
    const ToolingPaths tooling{QString::fromUtf8(LUDUS_TEST_PYTHON), {}, QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT)};
    RenderGraphShaderAssistance assistance(graph, editor, controller, tooling);
    assistance.Update(temporary.path(), 1, QStringLiteral("main.lushader.json"), sourceFile, MakeSettings(temporary));
    RenderGraphJob* jobOrNull = assistance.findChild<RenderGraphJob*>();
    REQUIRE(jobOrNull != nullptr);
    QComboBox* contextsOrNull = assistance.findChild<QComboBox*>(QStringLiteral("shaderProgramContext"));
    REQUIRE(contextsOrNull != nullptr);

    // Opening the source starts nothing; the picker is available but not prepared.
    CHECK(editor.GetShaderContextState().IsAvailable == true);
    CHECK(editor.GetShaderContextState().Contexts.isEmpty() == true);
    CHECK(jobOrNull->IsActive() == false);

    // Prepare from the picker: both programs are listed, the first selected.
    REQUIRE(editor.RequestShaderContext({}) == true);
    REQUIRE(QTest::qWaitFor([&editor]() { return editor.GetShaderContextState().Contexts.size() == 2; },
                            PREPARATION_WAIT_MILLISECONDS));
    REQUIRE(QTest::qWaitFor([jobOrNull]() { return jobOrNull->IsActive() == false; }, PREPARATION_WAIT_MILLISECONDS));
    const CodeShaderContextState prepared = editor.GetShaderContextState();
    CHECK(prepared.Contexts.at(0).Identity == QStringLiteral("Color"));
    CHECK(prepared.Contexts.at(1).Identity == QStringLiteral("Depth"));
    CHECK(prepared.Contexts.at(1).Label.contains(QStringLiteral("Depth")) == true);
    CHECK(prepared.Contexts.at(1).Detail.contains(QStringLiteral("main.lushader.json")) == true);
    CHECK(prepared.Selected == QStringLiteral("Color"));
    // Preparation ends at the missing slangd; the picker carries the same repair.
    CHECK(prepared.Message.contains(QStringLiteral("slangd")) == true);

    // Ask for Color again, then switch to Depth while that preparation is still running.
    REQUIRE(editor.RequestShaderContext(QStringLiteral("Color")) == true);
    CHECK(jobOrNull->IsActive() == true);
    REQUIRE(editor.RequestShaderContext(QStringLiteral("Depth")) == true);
    CHECK(editor.GetShaderContextState().Selected == QStringLiteral("Depth"));
    CHECK(contextsOrNull->currentData().toString() == QStringLiteral("Depth"));
    // Record every selection the provider publishes until the cancelled run has settled.
    QStringList selections;
    QObject::connect(&editor, &CodeEditor::ShaderContextStateChanged, &editor, [&editor, &selections]() {
        selections.append(editor.GetShaderContextState().Selected);
    });
    REQUIRE(QTest::qWaitFor(
        [jobOrNull, &editor]() {
            return jobOrNull->IsActive() == false &&
                   editor.GetShaderContextState().Message.contains(QStringLiteral("slangd")) == true;
        },
        PREPARATION_WAIT_MILLISECONDS));
    QTest::qWait(0);
    // The late Color preparation never reported itself as the selected context.
    CHECK(selections.contains(QStringLiteral("Color")) == false);
    CHECK(editor.GetShaderContextState().Selected == QStringLiteral("Depth"));
    CHECK(contextsOrNull->currentData().toString() == QStringLiteral("Depth"));
    CHECK(editor.GetShaderContextState().Contexts.size() == 2);
    REQUIRE(assistance.HasCurrentResourceApi() == true);
    CHECK(assistance.MatchesProgram(QStringLiteral("Color")) == false);
    CHECK(assistance.MatchesProgram(QStringLiteral("Depth")) == true);

    // Supersede a running request with two graph edits while the source bytes stay identical.
    const QString graphFile = QStringLiteral("rasterize.lurender.json");
    const QByteArray original = graph.GetDraft(graphFile);
    REQUIRE(editor.RequestShaderContext(QStringLiteral("Depth")) == true);
    REQUIRE(jobOrNull->IsActive() == true);
    QSignalSpy published(&assistance, &RenderGraphShaderAssistance::ResourceApiChanged);
    QByteArray disconnected = original;
    disconnected.replace("draw.color", "draw.stale");
    REQUIRE(disconnected != original);
    for (const QByteArray& bytes : {disconnected, original})
    {
        REQUIRE(graph.SetText(graphFile, bytes) == RenderGraphDocumentStatus::Ok);
        assistance.Update(temporary.path(),
                          1,
                          QStringLiteral("main.lushader.json"),
                          sourceFile,
                          MakeSettings(temporary));
        CHECK(assistance.HasCurrentResourceApi() == false);
    }
    REQUIRE(QTest::qWaitFor([&]() { return assistance.HasCurrentResourceApi(); }, PREPARATION_WAIT_MILLISECONDS));
    CHECK(published.size() == 1);
    CHECK(assistance.GetSelectedContext() == QStringLiteral("Depth"));
}

TEST_CASE("F12 and modifier-click resolve definitions in a shared LUSL header's selected draft",
          "[editor][render-graph][assistance][header-navigation]")
{
    if (qEnvironmentVariableIsEmpty("LUDUS_LUSLC") == true)
    {
        SKIP("Set LUDUS_LUSLC to exercise the LUSL language server.");
    }
    QTemporaryDir temporary;
    REQUIRE(temporary.isValid() == true);
    const QDir package(
        MakeAssistancePackage(temporary, {{"color.slang", "color.lusl"}, {"depth.slang", "depth.lusl"}}));
    const QString color = QStringLiteral("main_shaders/color.lusl");
    const QString depth = QStringLiteral("main_shaders/depth.lusl");
    const QString header = QStringLiteral("main_shaders/shared.luslh");
    const QString helper = QStringLiteral("main_shaders/helper.luslh");
    WriteSource(package, color, "#include \"shared.luslh\"\nfloat64 PSMain() { return SampleValue(); }\n");
    WriteSource(package, depth, "#include \"bridge.luslh\"\nfloat64 DepthMain() { return SampleValue(); }\n");
    WriteSource(package, QStringLiteral("main_shaders/bridge.luslh"), "#include \"shared.luslh\"\n");
    WriteSource(package, header, "#pragma once\n");
    WriteSource(package, helper, "#pragma once\n");

    CodeEditorArea area;
    RendererWorkspace workspace({QString::fromUtf8(LUDUS_TEST_PYTHON), {}, QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT)});
    workspace.SetCodeEditorArea(area);
    workspace.SetProject(temporary.path(), 1);
    workspace.SetBuildSettings(MakeSettings(temporary));
    workspace.SetLivePreview(false);
    REQUIRE(workspace.OpenGraph(package.filePath(QStringLiteral("main.lurender.json"))) == true);
    // Neither definition exists on disk. The depth module also supplies a declaration
    // before the shared include, which checking the header in isolation would miss.
    RenderGraphDocument& graph = workspace.GetDocument();
    REQUIRE(graph.SetText(helper, "#pragma once\nfloat64 ReadValue() { return 1.0; }\n") ==
            RenderGraphDocumentStatus::Ok);
    REQUIRE(graph.SetText(header,
                          "#pragma once\n#include \"helper.luslh\"\n"
                          "float64 LocalValue() { return ReadValue(); }\n"
                          "float64 SampleValue() { return LocalValue(); }\n") == RenderGraphDocumentStatus::Ok);
    REQUIRE(graph.SetText(depth, "float64 ReadDepth() { return 2.0; }\n" + graph.GetDraft(depth)) ==
            RenderGraphDocumentStatus::Ok);
    area.resize(1000, 650);
    area.show();
    area.activateWindow();
    const auto open = [&](const QString& file) -> CodeEditor& {
        REQUIRE(workspace.OpenGraphSource(file) == true);
        REQUIRE(area.GetActiveTabOrNull() != nullptr);
        CodeEditor& editor = area.GetActiveTabOrNull()->GetEditor();
        editor.setFocus();
        // Let Qt deliver the tab change and register its widget shortcuts before sending F12.
        QTest::qWait(0);
        REQUIRE(QTest::qWaitFor([&editor]() { return editor.hasFocus(); }, PREPARATION_WAIT_MILLISECONDS));
        return editor;
    };
    const auto goToDefinition =
        [&](CodeEditor& inoutEditor, const QString& name, const QString& destination, bool shouldClick) {
            const qsizetype call = inoutEditor.toPlainText().lastIndexOf(name);
            REQUIRE(call >= 0);
            QTextCursor cursor(inoutEditor.document());
            cursor.setPosition(static_cast<ludus::foundation::int32>(call) + 1);
            inoutEditor.setTextCursor(cursor);
            QSignalSpy requests(&inoutEditor.GetNavigation(), &CodeNavigation::Requested);
            if (shouldClick == true)
            {
                // Qt maps ControlModifier to Command on macOS.
                QTest::mouseClick(inoutEditor.viewport(),
                                  Qt::LeftButton,
                                  Qt::ControlModifier,
                                  inoutEditor.cursorRect().center());
            }
            else
            {
                QTest::keyClick(&inoutEditor, Qt::Key_F12);
            }
            REQUIRE(inoutEditor.GetLanguage() == CodeLanguage::Lusl);
            REQUIRE(inoutEditor.isReadOnly() == false);
            REQUIRE(requests.size() == 1);
            const qsizetype declaration = QString::fromUtf8(graph.GetDraft(destination)).indexOf(name);
            const bool hasArrived = QTest::qWaitFor(
                [&]() {
                    CodeDocumentTab* tabOrNull = area.GetActiveTabOrNull();
                    return tabOrNull != nullptr && tabOrNull->GetPath() == destination &&
                           tabOrNull->GetEditor().textCursor().selectedText() == name &&
                           tabOrNull->GetEditor().textCursor().selectionStart() == declaration;
                },
                PREPARATION_WAIT_MILLISECONDS);
            INFO(inoutEditor.GetShaderContextState().Message.toUtf8().constData());
            REQUIRE(hasArrived == true);
        };

    CodeEditor& shared = open(header);
    CHECK(shared.GetShaderContextState().IsAvailable == true);
    goToDefinition(shared, QStringLiteral("LocalValue"), header, false);
    REQUIRE(shared.GetShaderContextState().Contexts.size() == 2);
    CHECK(shared.GetShaderContextState().Selected == QStringLiteral("Color"));
    goToDefinition(shared, QStringLiteral("ReadValue"), helper, true);
    CodeEditor& nested = open(header);
    REQUIRE(nested.RequestShaderContext(QStringLiteral("Depth")) == true);
    REQUIRE(QTest::qWaitFor([&]() { return nested.GetAnalysisSource() == QStringLiteral("luslc"); },
                            PREPARATION_WAIT_MILLISECONDS));
    QTextCursor edit = nested.document()->find(QStringLiteral("ReadValue"));
    REQUIRE(edit.isNull() == false);
    edit.insertText(QStringLiteral("ReadDepth"));
    goToDefinition(nested, QStringLiteral("ReadDepth"), depth, false);
    goToDefinition(open(depth), QStringLiteral("SampleValue"), header, false);
    QFile saved(package.filePath(header));
    REQUIRE(saved.open(QIODevice::ReadOnly) == true);
    CHECK(saved.readAll() == "#pragma once\n");
}

TEST_CASE("Shared header edits refresh inactive shader tabs and Error List from the current draft",
          "[editor][render-graph][assistance][header-diagnostics]")
{
    if (qEnvironmentVariableIsEmpty("LUDUS_LUSLC") == true)
    {
        SKIP("Set LUDUS_LUSLC to exercise the LUSL language server.");
    }
    QTemporaryDir temporary;
    REQUIRE(temporary.isValid() == true);
    const QDir package(
        MakeAssistancePackage(temporary, {{"color.slang", "color.lusl"}, {"depth.slang", "depth.lusl"}}));
    const QString direct = QStringLiteral("main_shaders/color.lusl");
    const QString transitive = QStringLiteral("main_shaders/depth.lusl");
    const QString header = QStringLiteral("main_shaders/shared.luslh");
    const QByteArray missing = "#pragma once\n";
    const QByteArray repaired = missing + "static const float64 SHARED_VALUE = 1.0;\n";
    WriteSource(package, header, missing);
    WriteSource(package, QStringLiteral("main_shaders/bridge.luslh"), "#include \"shared.luslh\" // shared value\n");
    WriteSource(package, direct, "#include \"shared.luslh\"\nfloat64 PSMain() { return SHARED_VALUE; }\n");
    WriteSource(package, transitive, "#include \"bridge.luslh\"\nfloat64 DepthMain() { return SHARED_VALUE; }\n");

    CodeEditorArea area;
    RendererWorkspace workspace({QString::fromUtf8(LUDUS_TEST_PYTHON), {}, QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT)});
    workspace.SetCodeEditorArea(area);
    workspace.SetProject(temporary.path(), 1);
    workspace.SetBuildSettings(MakeSettings(temporary));
    workspace.SetLivePreview(false);
    REQUIRE(workspace.OpenGraph(package.filePath(QStringLiteral("main.lurender.json"))) == true);
    const auto open = [&workspace, &area](const QString& file) -> CodeEditor& {
        REQUIRE(workspace.OpenGraphSource(file) == true);
        REQUIRE(area.GetActiveTabOrNull() != nullptr);
        return area.GetActiveTabOrNull()->GetEditor();
    };
    CodeEditor& first = open(direct);
    RenderGraphShaderAssistance* assistanceOrNull =
        area.GetActiveTabOrNull()->findChild<RenderGraphShaderAssistance*>();
    REQUIRE(assistanceOrNull != nullptr);
    RenderGraphJob* preparationOrNull = assistanceOrNull->findChild<RenderGraphJob*>();
    REQUIRE(preparationOrNull != nullptr);
    Q_EMIT first.AssistanceRequested(false);
    const auto hasError = [](const CodeEditor& editor) {
        return editor.GetAnalysisDiagnosticCount() == 1 &&
               editor.GetAnalysisDiagnostic(0).Message.contains(QStringLiteral("unknown-name: 'SHARED_VALUE'"));
    };
    REQUIRE(QTest::qWaitFor([&]() { return hasError(first); }, PREPARATION_WAIT_MILLISECONDS));
    CodeEditor& second = open(transitive);
    CodeEditor& unrelated = open(QStringLiteral("main_shaders/geometry.slang"));
    QSignalSpy unrelatedChanges(&unrelated, &CodeEditor::ShaderContextStateChanged);
    CodeEditor& shared = open(header);
    const auto edit = [&shared](const QByteArray& text) {
        QTextCursor cursor(shared.document());
        cursor.select(QTextCursor::Document);
        cursor.insertText(QString::fromUtf8(text));
    };
    const auto isClean = [&]() {
        return first.GetAnalysisSource() == QStringLiteral("luslc") &&
               second.GetAnalysisSource() == QStringLiteral("luslc") && first.GetAnalysisDiagnosticCount() == 0 &&
               second.GetAnalysisDiagnosticCount() == 0 && workspace.GetAnalysisEntries().isEmpty() == true;
    };
    edit(repaired);
    REQUIRE(workspace.GetDocument().GetDraft(header) == repaired);
    REQUIRE(QTest::qWaitFor(isClean, PREPARATION_WAIT_MILLISECONDS));
    QFile disk(package.filePath(header));
    REQUIRE(disk.open(QIODevice::ReadOnly) == true);
    CHECK(disk.readAll() == missing);
    disk.close();
    REQUIRE(workspace.Save() == true);
    edit(missing);
    REQUIRE(QTest::qWaitFor([&]() { return hasError(first) == true && hasError(second) == true; },
                            PREPARATION_WAIT_MILLISECONDS));
    REQUIRE(workspace.GetAnalysisEntries().size() == 2);
    workspace.Undo();
    REQUIRE(workspace.GetDocument().GetDraft(header) == repaired);
    REQUIRE(QTest::qWaitFor(isClean, PREPARATION_WAIT_MILLISECONDS));
    workspace.Redo();
    REQUIRE(QTest::qWaitFor([&]() { return hasError(first) == true && hasError(second) == true; },
                            PREPARATION_WAIT_MILLISECONDS));
    // Supersede a running preparation, then repair again before the next capture.
    edit("#pragma once\nstatic const float64 SHARED_VALUE = STALE_NAME;\n");
    REQUIRE(QTest::qWaitFor([preparationOrNull]() { return preparationOrNull->IsActive(); },
                            PREPARATION_WAIT_MILLISECONDS));
    edit(missing);
    edit(repaired);
    REQUIRE(QTest::qWaitFor(isClean, PREPARATION_WAIT_MILLISECONDS));
    CHECK(unrelatedChanges.isEmpty() == true);
    CHECK(&area.GetActiveTabOrNull()->GetEditor() == &shared);
}

TEST_CASE("A Slang header edit refreshes an unchanged shader in its selected program",
          "[editor][render-graph][assistance][header-diagnostics][slang-native]")
{
    const QString server = qEnvironmentVariable("LUDUS_TEST_SLANGD");
    if (server.isEmpty() == true)
    {
        SKIP("Set LUDUS_TEST_SLANGD to exercise the installed Slang server.");
    }
    QTemporaryDir temporary;
    REQUIRE(temporary.isValid() == true);
    const QDir package(MakeAssistancePackage(temporary, {{"depth.slang", "color.slang"}}));
    const QString source = QStringLiteral("main_shaders/color.slang");
    const QString header = QStringLiteral("main_shaders/mode.slang");
    WriteSource(package, header, "#define FIRST 1\n");
    WriteSource(package, source, "#include \"mode.slang\"\n#if FIRST\n#endif\n#if SECOND\n#endif\n");
    RenderGraphDocument graph;
    REQUIRE(graph.Load(package.path(), QStringLiteral("main.lurender.json")) == RenderGraphDocumentStatus::Ok);
    RenderGraphCodeDocument host(graph);
    host.Bind(source, 1);
    CodeEditor editor;
    CodeDocumentController controller(editor);
    controller.Bind(&host);
    editor.SetLanguage(CodeLanguage::Slang);
    const ToolingPaths tooling{QString::fromUtf8(LUDUS_TEST_PYTHON), {}, QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT)};
    RenderGraphShaderAssistance assistance(graph, editor, controller, tooling);
    RenderGraphBuildSettings settings = MakeSettings(temporary);
    settings.Tools.Compiler = QFileInfo(server).dir().filePath(QStringLiteral("slangc"));
    const auto update = [&]() {
        assistance.Update(temporary.path(), 1, QStringLiteral("main.lushader.json"), source, settings);
    };
    update();
    assistance.SelectContext(QStringLiteral("Depth"));
    const auto hasWarning = [&editor](const QString& name) {
        return QTest::qWaitFor(
            [&]() {
                return editor.GetAnalysisDiagnosticCount() == 1 &&
                       editor.GetAnalysisDiagnostic(0).Message.contains(name);
            },
            PREPARATION_WAIT_MILLISECONDS);
    };
    REQUIRE(hasWarning(QStringLiteral("SECOND")) == true);
    REQUIRE(graph.SetText(header, "#define SECOND 1\n") == RenderGraphDocumentStatus::Ok);
    controller.Synchronize();
    update();
    REQUIRE(hasWarning(QStringLiteral("FIRST")) == true);
    CHECK(assistance.GetSelectedContext() == QStringLiteral("Depth"));
}

namespace
{
/// The SDK's scene declarations staged as an installed helper holds them, one LUSL fragment source
/// that calls TestVisibility, and the renderer workspace that edits it.
class VisibilityWorkspace final
{
public:
    explicit VisibilityWorkspace(const QByteArray& source)
        : mPackage(MakeAssistancePackage(mTemporary, {{"color.slang", "color.lusl"}})),
          mWorkspace({QString::fromUtf8(LUDUS_TEST_PYTHON), {}, QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT)})
    {
        // Byte for byte: the compiler recognizes only the SDK's own header.
        const QDir helper(mTemporary.filePath(QStringLiteral("helper")));
        for (const QString& header :
             {QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT "/modules/graphics/renderer/shaders/scene_shader.luslh"),
              QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT "/modules/foundation/math/shaders/foundation_math.luslh")})
        {
            REQUIRE(QFile::copy(header, helper.filePath(QFileInfo(header).fileName())) == true);
        }
        WriteSource(mPackage, SOURCE, source);
        WriteSource(mPackage, HEADER, "#pragma once\n");
        mWorkspace.SetCodeEditorArea(mArea);
        mWorkspace.SetProject(mTemporary.path(), 1);
        mWorkspace.SetBuildSettings(MakeSettings(mTemporary));
        mWorkspace.SetLivePreview(false);
        REQUIRE(mWorkspace.OpenGraph(mPackage.filePath(QStringLiteral("main.lurender.json"))) == true);
        REQUIRE(mWorkspace.OpenGraphSource(SOURCE) == true);
        REQUIRE(mArea.GetActiveTabOrNull() != nullptr);
        mArea.resize(1000, 650);
        mArea.show();
        Q_EMIT GetEditor().AssistanceRequested(false);
    }

    [[nodiscard]] CodeEditor& GetEditor()
    {
        return mArea.GetActiveTabOrNull()->GetEditor();
    }

    [[nodiscard]] RendererWorkspace& GetWorkspace()
    {
        return mWorkspace;
    }

    [[nodiscard]] QByteArray GetDraft()
    {
        return mWorkspace.GetDocument().GetDraft(SOURCE);
    }

    [[nodiscard]] QByteArray ReadSaved() const
    {
        QFile disk(mPackage.filePath(SOURCE));
        REQUIRE(disk.open(QIODevice::ReadOnly) == true);
        return disk.readAll();
    }

    /// Wait until the draft's analysis and the Error List both hold the one warning, or neither does.
    [[nodiscard]] bool WaitForWarning(bool isExpected)
    {
        return QTest::qWaitFor(
            [this, isExpected]() {
                const CodeEditor& editor = GetEditor();
                const int count = isExpected == true ? 1 : 0;
                return editor.GetAnalysisSource() == QStringLiteral("luslc") &&
                       editor.GetAnalysisDiagnosticCount() == count &&
                       mWorkspace.GetAnalysisEntries().size() == count &&
                       (isExpected == false || editor.GetAnalysisDiagnostic(0).Message.contains(
                                                   QStringLiteral("surface-visibility-origin")) == true);
            },
            PREPARATION_WAIT_MILLISECONDS);
    }

    /// Choose the receiver fix at `hit.PositionWorld` and return its preview.
    [[nodiscard]] CodeWorkspaceEditPreview& OpenPreview()
    {
        CodeEditor& editor = GetEditor();
        QTextCursor cursor(editor.document());
        cursor.setPosition(static_cast<int>(editor.toPlainText().indexOf(QStringLiteral("hit.PositionWorld"))));
        editor.setTextCursor(cursor);
        QAction* actionsOrNull = editor.findChild<QAction*>(QStringLiteral("codeEditorCodeActions"));
        REQUIRE(actionsOrNull != nullptr);
        // Losing focus dismisses a request that still waits for its context. Native Windows queues the focus
        // changes of the preview closed just before: deliver them first, and ask again after a later one.
        QCoreApplication::processEvents();
        const QSignalSpy dismissals(&editor, &CodeEditor::AssistanceDismissed);
        qsizetype dismissalCount = 0;
        actionsOrNull->trigger();
        QMenu* menuOrNull = nullptr;
        const bool hasMenu = QTest::qWaitFor(
            [&]() {
                for (QMenu* menu : editor.findChildren<QMenu*>(QStringLiteral("codeEditorCodeActionMenu")))
                {
                    menuOrNull = menu->isVisible() == true ? menu : menuOrNull;
                }
                if (menuOrNull == nullptr && dismissals.size() != dismissalCount)
                {
                    dismissalCount = dismissals.size();
                    actionsOrNull->trigger();
                }
                return menuOrNull != nullptr;
            },
            PREPARATION_WAIT_MILLISECONDS);
        // The status says why a request opened no menu.
        INFO(editor.GetShaderContextState().Message.toStdString());
        INFO("Dismissed requests: " << dismissalCount);
        REQUIRE(hasMenu == true);
        // The repair leads; argument migrations follow it.
        REQUIRE(menuOrNull->actions().isEmpty() == false);
        REQUIRE(menuOrNull->actions().at(0)->text() == QStringLiteral("Use surface hit as visibility receiver"));
        menuOrNull->actions().at(0)->trigger();
        menuOrNull->close();
        CodeWorkspaceEditPreview* previewOrNull = nullptr;
        for (CodeWorkspaceEditPreview* preview : editor.findChildren<CodeWorkspaceEditPreview*>())
        {
            previewOrNull = preview->isVisible() == true ? preview : previewOrNull;
        }
        REQUIRE(previewOrNull != nullptr);
        return *previewOrNull;
    }

    static inline const QString SOURCE = QStringLiteral("main_shaders/color.lusl");
    /// A project header a source may include.
    static inline const QString HEADER = QStringLiteral("main_shaders/shared.luslh");

private:
    QTemporaryDir mTemporary;
    QDir mPackage;
    CodeEditorArea mArea;
    RendererWorkspace mWorkspace;
};

/// A fragment source whose visibility call from a loaded hit is `call`.
QByteArray MakeVisibilitySource(const QByteArray& lightType, const QByteArray& call)
{
    return "#include \"scene_shader.luslh\"\n"
           "float32 Shade(in SceneContext scene, in RayLaunch launch, inout RayQueryContext queries,\n"
           "              in " +
           lightType +
           " light)\n"
           "{\n"
           "    SurfaceHit hit = void;\n"
           "    if (LoadVisibilitySurface(scene = scene, launch = launch, inoutQueries <=> queries, outHit => hit) !=\n"
           "        SceneQuery::Surface)\n"
           "    {\n"
           "        return 0.0;\n"
           "    }\n"
           "    return " +
           call +
           " == SceneQuery::Miss ? 1.0 : 0.0;\n"
           "}\n"
           "float32x4 PSMain()\n"
           "{\n"
           "    return float32x4(0.0);\n"
           "}\n";
}
} // namespace

TEST_CASE("A raw surface visibility origin shows one warning in the shader editor and Error List",
          "[editor][render-graph][assistance][visibility-origin]")
{
    if (qEnvironmentVariableIsEmpty("LUDUS_LUSLC") == true)
    {
        SKIP("Set LUDUS_LUSLC to exercise the LUSL language server.");
    }
    const QByteArray origin = "hit.PositionWorld";
    const QByteArray warned = MakeVisibilitySource(
        "IncidentLightSample",
        "TestVisibility(scene = scene, queries <=> queries, originWorld = " + origin + ", light = light)");
    VisibilityWorkspace session(warned);
    REQUIRE(session.WaitForWarning(true) == true);
    CodeEditor& editor = session.GetEditor();
    const CodeAnalysisDiagnostic warning = editor.GetAnalysisDiagnostic(0);
    CHECK(warning.Severity == CodeDiagnosticSeverity::Warning);
    CHECK(warning.Message.contains(QStringLiteral("'receiver = hit'")) == true);
    // The underline covers the whole authored member read.
    const ludus::foundation::int32 start = static_cast<ludus::foundation::int32>(warned.indexOf(origin));
    CHECK(warning.Start == start);
    CHECK(warning.End == start + static_cast<ludus::foundation::int32>(origin.size()));
    const QList<ErrorListEntry> entries = session.GetWorkspace().GetAnalysisEntries();
    REQUIRE(entries.size() == 1);
    CHECK(entries[0].Severity == ErrorListSeverity::Warning);
    CHECK(entries[0].File == VisibilityWorkspace::SOURCE);
    CHECK(entries[0].Location == QStringLiteral("11:77"));

    // Passing the hit as the receiver clears the warning from the draft, without a save.
    QByteArray repaired = warned;
    repaired.replace("originWorld = " + origin, "receiver = hit");
    QTextCursor cursor(editor.document());
    cursor.select(QTextCursor::Document);
    cursor.insertText(QString::fromUtf8(repaired));
    REQUIRE(session.WaitForWarning(false) == true);
}

TEST_CASE("The surface receiver fix confirms, applies as one edit and refreshes the Error List",
          "[editor][render-graph][assistance][visibility-origin][visibility-fix]")
{
    if (qEnvironmentVariableIsEmpty("LUDUS_LUSLC") == true)
    {
        SKIP("Set LUDUS_LUSLC to exercise the LUSL language server.");
    }
    struct Call final
    {
        QByteArray LightType;
        QByteArray Written;
        QByteArray Handwritten;
    };
    const QList<Call> calls{
        {"IncidentLightSample",
         "TestVisibility(scene = scene, queries <=> queries,\n"
         "                          originWorld = hit.PositionWorld, light = light)",
         "TestVisibility(scene = scene, queries <=> queries,\n"
         "                          receiver = hit, light = light)"},
        {"LightSample",
         "TestVisibility(scene = scene, queries <=> queries, originWorld = hit.PositionWorld, light = light)",
         "TestVisibility(scene = scene, queries <=> queries, receiver = hit, light = light)"},
    };
    for (const Call& call : calls)
    {
        INFO(call.Written.constData());
        const QByteArray warned = MakeVisibilitySource(call.LightType, call.Written);
        const QByteArray repaired = MakeVisibilitySource(call.LightType, call.Handwritten);
        VisibilityWorkspace session(warned);
        REQUIRE(session.WaitForWarning(true) == true);

        // Cancel is the default button and keeps the draft, the history and the warning.
        CodeWorkspaceEditPreview& cancelled = session.OpenPreview();
        const QDialogButtonBox* buttonsOrNull = cancelled.findChild<QDialogButtonBox*>();
        REQUIRE(buttonsOrNull != nullptr);
        QPushButton* cancelOrNull = buttonsOrNull->button(QDialogButtonBox::Cancel);
        REQUIRE(cancelOrNull != nullptr);
        CHECK(cancelOrNull->isDefault() == true);
        cancelOrNull->click();
        CHECK(session.GetDraft() == warned);
        CHECK(session.GetWorkspace().GetDocument().CanUndo() == false);
        CHECK(session.WaitForWarning(true) == true);

        // Another package file changes while the preview is open: the fix was proven against the old one.
        CodeWorkspaceEditPreview& stale = session.OpenPreview();
        REQUIRE(
            session.GetWorkspace().GetDocument().SetText(VisibilityWorkspace::HEADER, "#pragma once\n// Changed.\n") ==
            RenderGraphDocumentStatus::Ok);
        stale.accept();
        CHECK(session.GetDraft() == warned);
        session.GetWorkspace().Undo();
        REQUIRE(session.WaitForWarning(true) == true);

        session.OpenPreview().accept();
        CHECK(session.GetDraft() == repaired);
        CHECK(session.WaitForWarning(false) == true);
        session.GetWorkspace().Undo();
        CHECK(session.GetDraft() == warned);
        CHECK(session.WaitForWarning(true) == true);
        session.GetWorkspace().Redo();
        CHECK(session.GetDraft() == repaired);
        CHECK(session.WaitForWarning(false) == true);
        // Nothing was saved.
        CHECK(session.ReadSaved() == warned);
    }
}
#endif
