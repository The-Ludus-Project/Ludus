#include "internal/code_assistance.h"
#include "internal/code_document_controller.h"
#include "internal/code_editor.h"
#include "internal/render_graph_code_document.h"
#include "internal/render_graph_document.h"
#include "internal/render_graph_shader_assistance.h"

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
#include <QStringList>
#include <QTemporaryDir>
#include <QTest>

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
#endif
