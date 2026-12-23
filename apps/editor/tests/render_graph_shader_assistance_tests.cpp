#include "internal/code_assistance.h"
#include "internal/code_document_controller.h"
#include "internal/code_document_tab.h"
#include "internal/code_editor.h"
#include "internal/code_editor_area.h"
#include "internal/code_navigation.h"
#include "internal/error_list.h"
#include "internal/render_graph_code_document.h"
#include "internal/render_graph_document.h"
#include "internal/render_graph_shader_assistance.h"
#include "internal/renderer_workspace.h"

#include <ludus/foundation/base/types.h>

#include <catch2/catch_test_macros.hpp>

#include <QByteArray>
#include <QComboBox>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QLabel>
#include <QLineEdit>
#include <QList>
#include <QPair>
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
          "[editor][render-graph][assistance]")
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

TEST_CASE("A raw surface visibility origin shows one warning in the shader editor and Error List",
          "[editor][render-graph][assistance][visibility-origin]")
{
    if (qEnvironmentVariableIsEmpty("LUDUS_LUSLC") == true)
    {
        SKIP("Set LUDUS_LUSLC to exercise the LUSL language server.");
    }
    QTemporaryDir temporary;
    REQUIRE(temporary.isValid() == true);
    const QDir package(MakeAssistancePackage(temporary, {{"color.slang", "color.lusl"}}));
    // The SDK's own scene declarations, byte for byte, as an installed helper directory holds them.
    const QDir helper(temporary.filePath(QStringLiteral("helper")));
    REQUIRE(
        QFile::copy(QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT "/modules/graphics/renderer/shaders/scene_shader.luslh"),
                    helper.filePath(QStringLiteral("scene_shader.luslh"))) == true);
    REQUIRE(QFile::copy(QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT "/modules/foundation/math/shaders/math.luslh"),
                        helper.filePath(QStringLiteral("math.luslh"))) == true);
    const QString source = QStringLiteral("main_shaders/color.lusl");
    const QByteArray origin = "hit.PositionWorld";
    const QByteArray warned = "#include \"scene_shader.luslh\"\n"
                              "float32 Shade(in SceneContext scene, in RayLaunch launch, inout RayQueryContext "
                              "inoutQueries,\n"
                              "              in IncidentLightSample light)\n"
                              "{\n"
                              "    SurfaceHit hit = void;\n"
                              "    if (LoadVisibilitySurface(scene, launch, inout inoutQueries, out hit) != "
                              "SceneQuery::Surface)\n"
                              "    {\n"
                              "        return 0.0;\n"
                              "    }\n"
                              "    return TestVisibility(scene, inout inoutQueries, " +
                              origin +
                              ", light) == SceneQuery::Miss ? 1.0 : 0.0;\n"
                              "}\n"
                              "float32x4 PSMain()\n"
                              "{\n"
                              "    return float32x4(0.0);\n"
                              "}\n";
    WriteSource(package, source, warned);

    CodeEditorArea area;
    RendererWorkspace workspace({QString::fromUtf8(LUDUS_TEST_PYTHON), {}, QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT)});
    workspace.SetCodeEditorArea(area);
    workspace.SetProject(temporary.path(), 1);
    workspace.SetBuildSettings(MakeSettings(temporary));
    workspace.SetLivePreview(false);
    REQUIRE(workspace.OpenGraph(package.filePath(QStringLiteral("main.lurender.json"))) == true);
    REQUIRE(workspace.OpenGraphSource(source) == true);
    REQUIRE(area.GetActiveTabOrNull() != nullptr);
    CodeEditor& editor = area.GetActiveTabOrNull()->GetEditor();
    Q_EMIT editor.AssistanceRequested(false);
    const auto hasWarning = [&editor]() {
        return editor.GetAnalysisSource() == QStringLiteral("luslc") && editor.GetAnalysisDiagnosticCount() == 1 &&
               editor.GetAnalysisDiagnostic(0).Message.contains(QStringLiteral("surface-visibility-origin")) == true;
    };
    REQUIRE(QTest::qWaitFor(hasWarning, PREPARATION_WAIT_MILLISECONDS));
    const CodeAnalysisDiagnostic warning = editor.GetAnalysisDiagnostic(0);
    CHECK(warning.Severity == CodeDiagnosticSeverity::Warning);
    CHECK(warning.Message.contains(QStringLiteral("'receiver = hit'")) == true);
    // The underline covers the whole authored member read.
    const ludus::foundation::int32 start = static_cast<ludus::foundation::int32>(warned.indexOf(origin));
    CHECK(warning.Start == start);
    CHECK(warning.End == start + static_cast<ludus::foundation::int32>(origin.size()));
    const QList<ErrorListEntry> entries = workspace.GetAnalysisEntries();
    REQUIRE(entries.size() == 1);
    CHECK(entries[0].Severity == ErrorListSeverity::Warning);
    CHECK(entries[0].File == source);
    CHECK(entries[0].Location == QStringLiteral("10:54"));

    // Passing the hit as the receiver clears the warning from the draft, without a save.
    QByteArray repaired = warned;
    repaired.replace(origin, "hit");
    QTextCursor cursor(editor.document());
    cursor.select(QTextCursor::Document);
    cursor.insertText(QString::fromUtf8(repaired));
    REQUIRE(QTest::qWaitFor(
        [&]() {
            return editor.GetAnalysisSource() == QStringLiteral("luslc") && editor.GetAnalysisDiagnosticCount() == 0 &&
                   workspace.GetAnalysisEntries().isEmpty() == true;
        },
        PREPARATION_WAIT_MILLISECONDS));
}
#endif
