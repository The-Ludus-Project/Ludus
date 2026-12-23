// Pipeline authoring regressions run without a Renderer device, including sanitizer builds.
#include "internal/render_graph_build_limits.h"
#include "internal/render_graph_canvas.h"
#include "internal/render_graph_configuration_editor.h"
#include "internal/render_graph_document.h"
#include "internal/render_graph_pipeline.h"
#include "internal/render_graph_pipeline_node.h"
#include "internal/render_graph_shader_interface.h"

#include <ludus/foundation/base/types.h>

#include <catch2/catch_test_macros.hpp>

#include <QApplication>
#include <QComboBox>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QGroupBox>
#include <QHeaderView>
#include <QHelpEvent>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScrollBar>
#include <QSet>
#include <QSpinBox>
#include <QTabWidget>
#include <QTableWidget>
#include <QTemporaryDir>
#include <QTest>
#include <QToolButton>
#include <QToolTip>
#include <QVBoxLayout>

using namespace ludus::editor;
using namespace ludus::foundation;
namespace
{
// NOLINTBEGIN(bugprone-throwing-static-initialization): QStringLiteral data is static; the tests run after startup
const QString ROOT_GRAPH = QStringLiteral("main.lurender.json");
const QString LIBRARY = QStringLiteral("rasterize.lurender.json");
const QString DEFAULT_CONFIGURATION = QStringLiteral("Default");
// NOLINTEND(bugprone-throwing-static-initialization)
QString MakePackage(const QTemporaryDir& project)
{
    const QDir source(QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT "/tests/sdk_consumer/rg2/offscreen"));
    const QString package = QDir(project.path()).filePath(QStringLiteral("graphs"));
    for (const QString& file : {ROOT_GRAPH,
                                LIBRARY,
                                QStringLiteral("main.lushader.json.in"),
                                QStringLiteral("main_shaders/geometry.slang"),
                                QStringLiteral("main_shaders/color.slang"),
                                QStringLiteral("main_shaders/depth.slang")})
    {
        QFile input(source.filePath(file));
        REQUIRE(input.open(QIODevice::ReadOnly) == true);
        QByteArray bytes = input.readAll();
        bytes.replace("@RG2_TEST_PROFILES@", "[\"metal\", \"wgsl\"]");
        REQUIRE(QDir().mkpath(QFileInfo(QDir(package).filePath(file)).absolutePath()) == true);
        QFile output(QDir(package).filePath(file.endsWith(QStringLiteral(".in")) ? file.chopped(3) : file));
        REQUIRE(output.open(QIODevice::WriteOnly) == true);
        REQUIRE(output.write(bytes) == bytes.size());
    }
    return package;
}
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): graph file, then configuration ID
QJsonObject GetConfiguration(const RenderGraphDocument& document, const QString& file, const QString& configuration)
{
    QJsonObject graph;
    REQUIRE(document.GetGraph(file, graph) == true);
    const QJsonArray configurations = graph.value(QStringLiteral("configurations")).toArray();
    for (const QJsonValueConstRef value : configurations)
    {
        if (value.toObject().value(QStringLiteral("id")).toString() == configuration)
        {
            return value.toObject();
        }
    }
    return {};
}

QJsonObject GetNode(const RenderGraphDocument& document, const QString& identity)
{
    for (const QJsonValueConstRef node :
         GetConfiguration(document, ROOT_GRAPH, DEFAULT_CONFIGURATION).value(QStringLiteral("nodes")).toArray())
    {
        if (node.toObject().value(QStringLiteral("id")).toString() == identity)
        {
            return node.toObject();
        }
    }
    return {};
}
} // namespace

TEST_CASE("shared render sizes reject proven nested attachment mismatches before editing",
          "[editor][render-graph][render-size]")
{
    QTemporaryDir project;
    const QString package = MakePackage(project);
    RenderGraphDocument document;
    REQUIRE(document.Load(package, ROOT_GRAPH) == RenderGraphDocumentStatus::Ok);
    REQUIRE(document.Disconnect(ROOT_GRAPH,
                                DEFAULT_CONFIGURATION,
                                QStringLiteral("depth.texture"),
                                QStringLiteral("raster.depth")) == RenderGraphDocumentStatus::Ok);
    QJsonObject depth = GetNode(document, QStringLiteral("depth"));
    depth.insert(QStringLiteral("extent"), QJsonArray{97, 65});
    REQUIRE(document.ReplaceNode(ROOT_GRAPH, DEFAULT_CONFIGURATION, depth) == RenderGraphDocumentStatus::Ok);
    const uint64 revision = document.GetRevision();
    const RenderGraphLinkCheck mismatch = CheckRenderGraphLink(document,
                                                               ROOT_GRAPH,
                                                               DEFAULT_CONFIGURATION,
                                                               QStringLiteral("depth.texture"),
                                                               QStringLiteral("raster.depth"));
    CHECK(mismatch.Code == QStringLiteral("AttachmentMismatch"));
    CHECK(mismatch.Reason.contains(QStringLiteral("97 x 65")) == true);
    CHECK(mismatch.Reason.contains(QStringLiteral("96 x 64")) == true);
    CHECK(mismatch.Reason.contains(QStringLiteral("RenderSize")) == true);
    CHECK(document.GetRevision() == revision);
    REQUIRE(document.Connect(ROOT_GRAPH,
                             DEFAULT_CONFIGURATION,
                             QStringLiteral("depth.texture"),
                             QStringLiteral("raster.depth")) == RenderGraphDocumentStatus::Ok);
    CHECK(CheckRenderGraphLink(document,
                               ROOT_GRAPH,
                               DEFAULT_CONFIGURATION,
                               QStringLiteral("scene.scene"),
                               QStringLiteral("raster.scene"),
                               true)
              .IsLegal() == true);
    REQUIRE(document.Disconnect(ROOT_GRAPH,
                                DEFAULT_CONFIGURATION,
                                QStringLiteral("depth.texture"),
                                QStringLiteral("raster.depth")) == RenderGraphDocumentStatus::Ok);
    depth.insert(QStringLiteral("extent"), QStringLiteral("RenderSize"));
    REQUIRE(document.ReplaceNode(ROOT_GRAPH, DEFAULT_CONFIGURATION, depth) == RenderGraphDocumentStatus::Ok);
    // An unbound size is unknown; accepting this wire must not invent dimensions.
    CHECK(CheckRenderGraphLink(document,
                               ROOT_GRAPH,
                               DEFAULT_CONFIGURATION,
                               QStringLiteral("depth.texture"),
                               QStringLiteral("raster.depth"))
              .IsLegal() == true);
    REQUIRE(document.Connect(ROOT_GRAPH,
                             DEFAULT_CONFIGURATION,
                             QStringLiteral("depth.texture"),
                             QStringLiteral("raster.depth")) == RenderGraphDocumentStatus::Ok);
    const QJsonObject size{{QStringLiteral("id"), QStringLiteral("size")},
                           {QStringLiteral("kind"), QStringLiteral("RenderSize")},
                           {QStringLiteral("extent"), QJsonArray{97, 65}}};
    REQUIRE(document.AddNode(ROOT_GRAPH, DEFAULT_CONFIGURATION, size) == RenderGraphDocumentStatus::Ok);
    CHECK(CheckRenderGraphLink(document,
                               ROOT_GRAPH,
                               DEFAULT_CONFIGURATION,
                               QStringLiteral("size.size"),
                               QStringLiteral("depth.size"))
              .Code == QStringLiteral("AttachmentMismatch"));
    QJsonObject matching = size;
    matching.insert(QStringLiteral("extent"), QJsonArray{96, 64});
    REQUIRE(document.ReplaceNode(ROOT_GRAPH, DEFAULT_CONFIGURATION, matching) == RenderGraphDocumentStatus::Ok);
    CHECK(CheckRenderGraphLink(document,
                               ROOT_GRAPH,
                               DEFAULT_CONFIGURATION,
                               QStringLiteral("size.size"),
                               QStringLiteral("depth.size"))
              .IsLegal() == true);
    REQUIRE(document.Connect(ROOT_GRAPH,
                             DEFAULT_CONFIGURATION,
                             QStringLiteral("size.size"),
                             QStringLiteral("depth.size")) == RenderGraphDocumentStatus::Ok);
    QJsonObject graph;
    REQUIRE(document.GetGraph(ROOT_GRAPH, graph) == true);
    CHECK(graph.value(QStringLiteral("version")).toInt() == 2);
    QString error;
    depth.insert(QStringLiteral("extent"), QJsonArray{96, 64});
    const uint64 connectedRevision = document.GetRevision();
    CHECK(document.ReplaceNode(ROOT_GRAPH, DEFAULT_CONFIGURATION, depth, &error) ==
          RenderGraphDocumentStatus::InvalidEdit);
    CHECK(error.contains(QStringLiteral("Disconnect depth.size")) == true);
    CHECK(document.GetRevision() == connectedRevision);
    REQUIRE(document.Undo() == true);
    CHECK(
        GetConfiguration(document, ROOT_GRAPH, DEFAULT_CONFIGURATION).value(QStringLiteral("edges")).toArray().size() ==
        6);
    REQUIRE(document.Redo() == true);
    QStringList saved;
    REQUIRE(document.Save(saved) == RenderGraphDocumentStatus::Ok);
    RenderGraphDocument reopened;
    REQUIRE(reopened.Load(package, ROOT_GRAPH) == RenderGraphDocumentStatus::Ok);
    CHECK(GetNode(reopened, QStringLiteral("depth")).value(QStringLiteral("extent")) == QStringLiteral("RenderSize"));
}

TEST_CASE("texture-derived size ports accept color and depth but reject values and cycles",
          "[editor][render-graph][render-size]")
{
    QTemporaryDir project;
    RenderGraphDocument document;
    REQUIRE(document.Load(MakePackage(project), ROOT_GRAPH) == RenderGraphDocumentStatus::Ok);
    const QJsonObject size{{QStringLiteral("id"), QStringLiteral("size")},
                           {QStringLiteral("kind"), QStringLiteral("RenderSize")},
                           {QStringLiteral("extent"), QStringLiteral("Texture")}};
    REQUIRE(document.AddNode(ROOT_GRAPH, DEFAULT_CONFIGURATION, size) == RenderGraphDocumentStatus::Ok);
    for (const QString& source : {QStringLiteral("color.texture"), QStringLiteral("depth.texture")})
    {
        CHECK(CheckRenderGraphLink(document, ROOT_GRAPH, DEFAULT_CONFIGURATION, source, QStringLiteral("size.texture"))
                  .IsLegal() == true);
    }
    CHECK(CheckRenderGraphLink(document,
                               ROOT_GRAPH,
                               DEFAULT_CONFIGURATION,
                               QStringLiteral("scene.scene"),
                               QStringLiteral("size.texture"))
              .Code == QStringLiteral("TypeMismatch"));
    QJsonObject depth = GetNode(document, QStringLiteral("depth"));
    depth.insert(QStringLiteral("extent"), QStringLiteral("RenderSize"));
    REQUIRE(document.ReplaceNode(ROOT_GRAPH, DEFAULT_CONFIGURATION, depth) == RenderGraphDocumentStatus::Ok);
    REQUIRE(document.Connect(ROOT_GRAPH,
                             DEFAULT_CONFIGURATION,
                             QStringLiteral("size.size"),
                             QStringLiteral("depth.size")) == RenderGraphDocumentStatus::Ok);
    CHECK(CheckRenderGraphLink(document,
                               ROOT_GRAPH,
                               DEFAULT_CONFIGURATION,
                               QStringLiteral("depth.texture"),
                               QStringLiteral("size.texture"))
              .Code == QStringLiteral("Cycle"));
}

TEST_CASE("pipeline texture contracts check samples and allow fixed ray launch sizes",
          "[editor][render-graph][render-size]")
{
    QTemporaryDir project;
    RenderGraphDocument document;
    REQUIRE(document.Load(MakePackage(project), ROOT_GRAPH) == RenderGraphDocumentStatus::Ok);
    QJsonObject pipeline = MakePipelineNode(QStringLiteral("GraphicsPipeline"), QStringLiteral("work"));
    pipeline.insert(QStringLiteral("inputs"),
                    QJsonArray{QJsonObject{{QStringLiteral("id"), QStringLiteral("color")},
                                           {QStringLiteral("type"), QStringLiteral("ColorTexture")},
                                           {QStringLiteral("required"), true}}});
    pipeline.insert(QStringLiteral("outputs"),
                    QJsonArray{QJsonObject{{QStringLiteral("id"), QStringLiteral("color")},
                                           {QStringLiteral("type"), QStringLiteral("ColorTexture")},
                                           {QStringLiteral("target"), QStringLiteral("color")},
                                           {QStringLiteral("format"), QStringLiteral("RGBA8Unorm")},
                                           {QStringLiteral("load"), QStringLiteral("Clear")},
                                           {QStringLiteral("store"), QStringLiteral("Store")}}});
    QJsonObject state = pipeline.value(QStringLiteral("state")).toObject();
    state.insert(QStringLiteral("samples"), 2);
    pipeline.insert(QStringLiteral("state"), state);
    REQUIRE(document.AddNode(ROOT_GRAPH, DEFAULT_CONFIGURATION, pipeline) == RenderGraphDocumentStatus::Ok);
    CHECK(CheckRenderGraphLink(document,
                               ROOT_GRAPH,
                               DEFAULT_CONFIGURATION,
                               QStringLiteral("color.texture"),
                               QStringLiteral("work.color"))
              .Code == QStringLiteral("AttachmentMismatch"));
    state.insert(QStringLiteral("samples"), 1);
    pipeline.insert(QStringLiteral("state"), state);
    REQUIRE(document.ReplaceNode(ROOT_GRAPH, DEFAULT_CONFIGURATION, pipeline) == RenderGraphDocumentStatus::Ok);
    CHECK(CheckRenderGraphLink(document,
                               ROOT_GRAPH,
                               DEFAULT_CONFIGURATION,
                               QStringLiteral("color.texture"),
                               QStringLiteral("work.color"))
              .IsLegal() == true);
    QJsonObject ray = MakePipelineNode(QStringLiteral("RayTracingPipeline"), QStringLiteral("ray"));
    ray.insert(QStringLiteral("inputs"), pipeline.value(QStringLiteral("inputs")));
    ray.insert(QStringLiteral("outputs"), pipeline.value(QStringLiteral("outputs")));
    ray.insert(QStringLiteral("invocation"), QJsonObject{{QStringLiteral("dimensions"), QJsonArray{1, 2, 1}}});
    REQUIRE(document.AddNode(ROOT_GRAPH, DEFAULT_CONFIGURATION, ray) == RenderGraphDocumentStatus::Ok);
    CHECK(CheckRenderGraphLink(document,
                               ROOT_GRAPH,
                               DEFAULT_CONFIGURATION,
                               QStringLiteral("color.texture"),
                               QStringLiteral("ray.color"))
              .IsLegal() == true);
    ray.insert(QStringLiteral("invocation"),
               QJsonObject{{QStringLiteral("dimensions"), QStringLiteral("ColorTarget")}});
    REQUIRE(document.ReplaceNode(ROOT_GRAPH, DEFAULT_CONFIGURATION, ray) == RenderGraphDocumentStatus::Ok);
    CHECK(CheckRenderGraphLink(document,
                               ROOT_GRAPH,
                               DEFAULT_CONFIGURATION,
                               QStringLiteral("color.texture"),
                               QStringLiteral("ray.color"))
              .IsLegal() == true);
    // Scene compute also accepts a fixed launch with an independently sized color target.
    QJsonObject kernel;
    REQUIRE(MakeSceneComputeNode(MakePipelineNode(QStringLiteral("ComputePipeline"), QStringLiteral("kernel")),
                                 kernel) == true);
    QJsonArray kernelInputs = kernel.value(QStringLiteral("inputs")).toArray();
    kernelInputs.append(pipeline.value(QStringLiteral("inputs")).toArray().at(0));
    kernel.insert(QStringLiteral("inputs"), kernelInputs);
    kernel.insert(QStringLiteral("outputs"), pipeline.value(QStringLiteral("outputs")));
    kernel.insert(QStringLiteral("invocation"), QJsonObject{{QStringLiteral("dimensions"), QJsonArray{1, 2, 1}}});
    REQUIRE(document.AddNode(ROOT_GRAPH, DEFAULT_CONFIGURATION, kernel) == RenderGraphDocumentStatus::Ok);
    CHECK(CheckRenderGraphLink(document,
                               ROOT_GRAPH,
                               DEFAULT_CONFIGURATION,
                               QStringLiteral("color.texture"),
                               QStringLiteral("kernel.color"))
              .IsLegal() == true);
    kernel.insert(QStringLiteral("invocation"),
                  QJsonObject{{QStringLiteral("dimensions"), QStringLiteral("ColorTarget")}});
    REQUIRE(document.ReplaceNode(ROOT_GRAPH, DEFAULT_CONFIGURATION, kernel) == RenderGraphDocumentStatus::Ok);
    CHECK(CheckRenderGraphLink(document,
                               ROOT_GRAPH,
                               DEFAULT_CONFIGURATION,
                               QStringLiteral("color.texture"),
                               QStringLiteral("kernel.color"))
              .IsLegal() == true);
    const QJsonObject recursive{{QStringLiteral("id"), QStringLiteral("recursive_draft")},
                                {QStringLiteral("kind"), QStringLiteral("Subgraph")},
                                {QStringLiteral("asset"), ROOT_GRAPH},
                                {QStringLiteral("configuration"), DEFAULT_CONFIGURATION}};
    REQUIRE(document.AddNode(ROOT_GRAPH, DEFAULT_CONFIGURATION, recursive) == RenderGraphDocumentStatus::Ok);
    CHECK(CheckRenderGraphLink(document,
                               ROOT_GRAPH,
                               DEFAULT_CONFIGURATION,
                               QStringLiteral("color.texture"),
                               QStringLiteral("ray.color"))
              .IsLegal() == true);
}

TEST_CASE("ray launch sizing derives from color by default and preserves explicit drafts",
          "[editor][render-graph][pipeline]")
{
    const QJsonObject node = MakePipelineNode(QStringLiteral("RayTracingPipeline"), QStringLiteral("trace"));
    CHECK(node.value(QStringLiteral("invocation")).toObject().value(QStringLiteral("dimensions")) ==
          QStringLiteral("ColorTarget"));
    RenderGraphPipelineEditor editor(node);
    QJsonObject applied;
    QObject::connect(&editor, &RenderGraphPipelineEditor::Edited, &editor, [&applied](const QJsonObject& candidate) {
        applied = candidate;
    });
    QComboBox* mode = editor.findChild<QComboBox*>(QStringLiteral("rayLaunchSizeMode"));
    QSpinBox* width = editor.findChild<QSpinBox*>(QStringLiteral("rayLaunchDimension0"));
    REQUIRE(mode != nullptr);
    REQUIRE(width != nullptr);
    CHECK(mode->currentText() == QStringLiteral("Match color target"));
    CHECK(applied.isEmpty() == true);
    mode->setCurrentIndex(1);
    width->setValue(97);
    CHECK(applied.value(QStringLiteral("invocation")).toObject().value(QStringLiteral("dimensions")).toArray() ==
          QJsonArray{97, 1, 1});
    mode->setCurrentIndex(0);
    CHECK(applied.value(QStringLiteral("invocation")).toObject().value(QStringLiteral("dimensions")) ==
          QStringLiteral("ColorTarget"));

    QJsonObject legacy = node;
    legacy.insert(
        QStringLiteral("invocation"),
        QJsonObject{{QStringLiteral("dimensions"), QJsonArray{96, 64, 1}}, {QStringLiteral("storage_texture"), true}});
    RenderGraphPipelineEditor legacyEditor(legacy);
    QComboBox* legacyMode = legacyEditor.findChild<QComboBox*>(QStringLiteral("rayLaunchSizeMode"));
    REQUIRE(legacyMode != nullptr);
    CHECK(legacyMode->currentText() == QStringLiteral("Explicit size"));
    QJsonObject legacyApplied;
    QObject::connect(&legacyEditor,
                     &RenderGraphPipelineEditor::Edited,
                     &legacyEditor,
                     [&legacyApplied](const QJsonObject& candidate) { legacyApplied = candidate; });
    CHECK(legacyApplied.isEmpty() == true);
    legacyMode->setCurrentIndex(0);
    CHECK(legacyApplied.value(QStringLiteral("invocation")).toObject().value(QStringLiteral("dimensions")) ==
          QStringLiteral("ColorTarget"));
    legacyMode->setCurrentIndex(1);
    CHECK(legacyApplied.value(QStringLiteral("invocation")).toObject().value(QStringLiteral("dimensions")).toArray() ==
          QJsonArray{96, 64, 1});
    QComboBox* colorOutput = legacyEditor.findChild<QComboBox*>(QStringLiteral("renderGraphColorOutputAccess"));
    REQUIRE(colorOutput != nullptr);
    CHECK(colorOutput->currentText() == QStringLiteral("Shader read/write"));
    const QJsonObject storageLaunch = legacyApplied.value(QStringLiteral("invocation")).toObject();
    CHECK(storageLaunch.value(QStringLiteral("dimensions")).toArray() == QJsonArray{96, 64, 1});
    CHECK(storageLaunch.value(QStringLiteral("storage_texture")).toBool() == true);
    legacyMode->setCurrentText(QStringLiteral("Match color target"));
    const QJsonObject matchedLaunch = legacyApplied.value(QStringLiteral("invocation")).toObject();
    CHECK(matchedLaunch.value(QStringLiteral("dimensions")) == QStringLiteral("ColorTarget"));
    CHECK(matchedLaunch.value(QStringLiteral("storage_texture")).toBool() == true);
    colorOutput->setCurrentText(QStringLiteral("Store returned RGB"));
    const QJsonObject returnedLaunch = legacyApplied.value(QStringLiteral("invocation")).toObject();
    CHECK(returnedLaunch.value(QStringLiteral("dimensions")) == QStringLiteral("ColorTarget"));
    CHECK(returnedLaunch.contains(QStringLiteral("storage_texture")) == false);
}

TEST_CASE("each writable ray texture has its own shader access mode", "[editor][render-graph][pipeline]")
{
    RenderGraphPipelineEditor editor(MakePipelineNode(QStringLiteral("RayTracingPipeline"), QStringLiteral("trace")));
    QJsonObject applied;
    QObject::connect(&editor, &RenderGraphPipelineEditor::Edited, &editor, [&applied](const QJsonObject& candidate) {
        applied = candidate;
    });
    QPushButton* add = editor.findChild<QPushButton*>(QStringLiteral("renderGraphAdd_outputs"));
    REQUIRE(add != nullptr);
    add->click();
    add->click();
    const QList<QComboBox*> choices =
        editor.findChildren<QComboBox*>(QStringLiteral("renderGraphWritableTextureAccess"));
    REQUIRE(choices.size() == 2);
    choices.at(0)->setCurrentText(QStringLiteral("Shader read/write"));
    QJsonArray outputs = applied.value(QStringLiteral("outputs")).toArray();
    REQUIRE(outputs.size() == 2);
    CHECK(outputs.at(0).toObject().value(QStringLiteral("access")) == QStringLiteral("ShaderReadWrite"));
    CHECK(outputs.at(0).toObject().value(QStringLiteral("load")) == QStringLiteral("Load"));
    CHECK(outputs.at(1).toObject().contains(QStringLiteral("access")) == false);
    CHECK(outputs.at(1).toObject().value(QStringLiteral("load")) == QStringLiteral("Clear"));
    choices.at(1)->setCurrentText(QStringLiteral("Shader read/write"));
    outputs = applied.value(QStringLiteral("outputs")).toArray();
    CHECK(outputs.at(1).toObject().value(QStringLiteral("access")) == QStringLiteral("ShaderReadWrite"));
    CHECK(outputs.at(0).toObject().value(QStringLiteral("target")) !=
          outputs.at(1).toObject().value(QStringLiteral("target")));
    CHECK(applied.value(QStringLiteral("invocation")).toObject().value(QStringLiteral("dimensions")) ==
          QStringLiteral("ColorTarget"));
}

TEST_CASE("pipeline nodes edit custom interfaces with connection-safe undo and save",
          "[editor][render-graph][pipeline]")
{
    QTemporaryDir project;
    const QString package = MakePackage(project);
    RenderGraphDocument document;
    REQUIRE(document.Load(package, ROOT_GRAPH) == RenderGraphDocumentStatus::Ok);
    for (const QString& kind :
         {QStringLiteral("GraphicsPipeline"), QStringLiteral("ComputePipeline"), QStringLiteral("RayTracingPipeline")})
    {
        const QJsonObject node = MakePipelineNode(kind, QStringLiteral("work"));
        REQUIRE(document.AddNode(ROOT_GRAPH, DEFAULT_CONFIGURATION, node) == RenderGraphDocumentStatus::Ok);
        QJsonObject graph;
        REQUIRE(document.GetGraph(ROOT_GRAPH, graph) == true);
        CHECK(graph.value(QStringLiteral("version")).toInt() == 2);
        RenderGraphNodePorts ports;
        REQUIRE(GetRenderGraphNodePorts(document, node, ports) == true);
        CHECK(ports.Inputs.isEmpty() == true);
        CHECK(ports.Outputs.isEmpty() == true);
        REQUIRE(document.Undo() == true);
    }
    QJsonObject node = MakePipelineNode(QStringLiteral("ComputePipeline"), QStringLiteral("work"));
    node.insert(QStringLiteral("inputs"),
                QJsonArray{QJsonObject{{QStringLiteral("id"), QStringLiteral("image")},
                                       {QStringLiteral("type"), QStringLiteral("ColorTexture")},
                                       {QStringLiteral("required"), true}}});
    REQUIRE(document.AddNode(ROOT_GRAPH, DEFAULT_CONFIGURATION, node) == RenderGraphDocumentStatus::Ok);
    REQUIRE(document.Connect(ROOT_GRAPH,
                             DEFAULT_CONFIGURATION,
                             QStringLiteral("color.texture"),
                             QStringLiteral("work.image")) == RenderGraphDocumentStatus::Ok);
    QJsonObject removed = node;
    removed.insert(QStringLiteral("inputs"), QJsonArray{});
    const uint64 revision = document.GetRevision();
    QString replacementError;
    CHECK(document.ReplaceNode(ROOT_GRAPH, DEFAULT_CONFIGURATION, removed, &replacementError) ==
          RenderGraphDocumentStatus::InvalidEdit);
    CHECK(replacementError.contains(QStringLiteral("work.image")) == true);
    CHECK(replacementError.contains(QStringLiteral("Disconnect")) == true);
    CHECK(document.GetRevision() == revision);
    REQUIRE(document.Disconnect(ROOT_GRAPH,
                                DEFAULT_CONFIGURATION,
                                QStringLiteral("color.texture"),
                                QStringLiteral("work.image")) == RenderGraphDocumentStatus::Ok);
    REQUIRE(document.ReplaceNode(ROOT_GRAPH, DEFAULT_CONFIGURATION, removed) == RenderGraphDocumentStatus::Ok);
    REQUIRE(document.Undo() == true);
    RenderGraphCanvas canvas(document);
    canvas.ShowConfiguration(ROOT_GRAPH, DEFAULT_CONFIGURATION);
    CHECK(canvas.GetPortPosition(QStringLiteral("work.image"), false).isNull() == false);
    QStringList saved;
    REQUIRE(document.Save(saved) == RenderGraphDocumentStatus::Ok);
    RenderGraphDocument reloaded;
    REQUIRE(reloaded.Load(package, ROOT_GRAPH) == RenderGraphDocumentStatus::Ok);
    CHECK(reloaded.GetDraft(ROOT_GRAPH) == document.GetDraft(ROOT_GRAPH));
}

TEST_CASE("A migrated draw switches to blended loads in one undoable edit",
          "[editor][render-graph][pipeline][draw-selection]")
{
    QTemporaryDir project;
    RenderGraphDocument document;
    REQUIRE(document.Load(MakePackage(project), ROOT_GRAPH) == RenderGraphDocumentStatus::Ok);
    const QString configuration = QStringLiteral("ColorAndDepth");
    const QJsonObject original = GetConfiguration(document, LIBRARY, configuration);
    const QJsonObject manifest =
        QJsonDocument::fromJson(document.GetDraft(QStringLiteral("main.lushader.json"))).object();
    QJsonObject node;
    REQUIRE(MigrateRasterNode(original.value(QStringLiteral("nodes")).toArray().first().toObject(), manifest, node) ==
            true);
    RenderGraphPipelineEditor editor(node);
    QJsonObject applied;
    QObject::connect(&editor, &RenderGraphPipelineEditor::Edited, &editor, [&applied](const QJsonObject& candidate) {
        applied = candidate;
    });
    QComboBox* selectionOrNull = editor.findChild<QComboBox*>(QStringLiteral("renderGraphDrawSelection"));
    REQUIRE(selectionOrNull != nullptr);
    CHECK(selectionOrNull->currentData() == QStringLiteral("Both"));
    selectionOrNull->setCurrentIndex(selectionOrNull->findData(QStringLiteral("Transparent")));
    REQUIRE(applied.value(QStringLiteral("state")).toObject().value(QStringLiteral("blend")) ==
            QStringLiteral("Premultiplied"));
    QString error;
    const RenderGraphDocumentStatus status = document.ReplaceNode(LIBRARY, configuration, applied, &error);
    INFO(error.toStdString());
    REQUIRE(status == RenderGraphDocumentStatus::Ok);
    const QByteArray accepted = document.GetDraft(LIBRARY);
    QJsonObject invocation = applied.value(QStringLiteral("invocation")).toObject();
    invocation.insert(QStringLiteral("order"), QStringLiteral("State"));
    applied.insert(QStringLiteral("invocation"), invocation);
    CHECK(document.ReplaceNode(LIBRARY, configuration, applied, &error) == RenderGraphDocumentStatus::InvalidEdit);
    CHECK(error.contains(QStringLiteral("Back to front")) == true);
    CHECK(document.GetDraft(LIBRARY) == accepted);
    REQUIRE(document.Undo() == true);
    CHECK(GetConfiguration(document, LIBRARY, configuration) == original);
}

TEST_CASE("legacy raster conversion retains shader state and resource ports", "[editor][render-graph][pipeline]")
{
    QTemporaryDir project;
    const QString package = MakePackage(project);
    RenderGraphDocument document;
    REQUIRE(document.Load(package, ROOT_GRAPH) == RenderGraphDocumentStatus::Ok);
    const QJsonObject configuration = GetConfiguration(document, LIBRARY, QStringLiteral("ColorAndDepth"));
    const QJsonObject original = configuration.value(QStringLiteral("nodes")).toArray().at(0).toObject();
    const QJsonObject manifest =
        QJsonDocument::fromJson(document.GetDraft(QStringLiteral("main.lushader.json"))).object();
    QJsonObject node;
    REQUIRE(MigrateRasterNode(original, manifest, node) == true);
    CHECK(node.value(QStringLiteral("id")) == original.value(QStringLiteral("id")));
    REQUIRE(document.ReplaceNode(LIBRARY, QStringLiteral("ColorAndDepth"), node) == RenderGraphDocumentStatus::Ok);
    RenderGraphNodePorts before;
    RenderGraphNodePorts after;
    REQUIRE(GetRenderGraphNodePorts(document, original, before) == true);
    REQUIRE(GetRenderGraphNodePorts(document, node, after) == true);
    CHECK(after.Inputs.size() == before.Inputs.size() + 3);
    CHECK(before.Outputs.size() == after.Outputs.size());
    CHECK(node.value(QStringLiteral("shaders")).toArray().size() == 2);
    REQUIRE(document.Undo() == true);
    CHECK(GetConfiguration(document, LIBRARY, QStringLiteral("ColorAndDepth")) == configuration);

    QJsonObject disabled = original;
    disabled.insert(QStringLiteral("enabled"), false);
    REQUIRE(MigrateRasterNode(disabled, manifest, node) == true);
    CHECK(node.value(QStringLiteral("enabled")) == QJsonValue(false));

    QJsonObject ambiguous = manifest;
    QJsonArray techniques = ambiguous.value(QStringLiteral("techniques")).toArray();
    QJsonObject technique = techniques.at(0).toObject();
    QJsonArray recipes = technique.value(QStringLiteral("recipes")).toArray();
    recipes.append(recipes.at(0));
    technique.insert(QStringLiteral("recipes"), recipes);
    techniques.replace(0, technique);
    ambiguous.insert(QStringLiteral("techniques"), techniques);
    const QJsonObject previous = node;
    CHECK(MigrateRasterNode(original, ambiguous, node) == false);
    CHECK(node == previous);
}

TEST_CASE("pipeline shader creation commits source manifest and references together",
          "[editor][render-graph][pipeline][shader-creation]")
{
    QTemporaryDir project;
    const QString package = MakePackage(project);
    RenderGraphDocument document;
    REQUIRE(document.Load(package, ROOT_GRAPH) == RenderGraphDocumentStatus::Ok);
    QJsonObject node = MakePipelineNode(QStringLiteral("RayTracingPipeline"), QStringLiteral("rays"));
    REQUIRE(document.AddNode(ROOT_GRAPH, DEFAULT_CONFIGURATION, node) == RenderGraphDocumentStatus::Ok);
    const QByteArray originalGraph = document.GetDraft(ROOT_GRAPH);
    const QString manifestFile = QStringLiteral("main.lushader.json");
    const QByteArray originalManifest = document.GetDraft(manifestFile);
    const QStringList originalFiles = document.GetFiles();
    const QJsonArray shaders{QJsonObject{{QStringLiteral("id"), QStringLiteral("raygen")},
                                         {QStringLiteral("stage"), QStringLiteral("ray_generation")},
                                         {QStringLiteral("program"), QStringLiteral("Program")}},
                             QJsonObject{{QStringLiteral("id"), QStringLiteral("closestHit")},
                                         {QStringLiteral("stage"), QStringLiteral("closest_hit")},
                                         {QStringLiteral("program"), QStringLiteral("Program")}}};
    node.insert(QStringLiteral("shaders"), shaders);
    const uint64 revision = document.GetRevision();
    REQUIRE(document.ApplyPipeline(ROOT_GRAPH, DEFAULT_CONFIGURATION, node) == RenderGraphDocumentStatus::Ok);
    CHECK(document.GetRevision() == revision + 1);
    const QByteArray createdGraph = document.GetDraft(ROOT_GRAPH);
    const QByteArray createdManifest = document.GetDraft(manifestFile);
    const QStringList createdFiles = document.GetFiles();
    const QJsonObject configuration = GetConfiguration(document, ROOT_GRAPH, DEFAULT_CONFIGURATION);
    const QJsonArray assigned = configuration.value(QStringLiteral("nodes"))
                                    .toArray()
                                    .last()
                                    .toObject()
                                    .value(QStringLiteral("shaders"))
                                    .toArray();
    const QJsonArray programs =
        QJsonDocument::fromJson(createdManifest).object().value(QStringLiteral("programs")).toArray();
    REQUIRE(assigned.size() == 2);
    REQUIRE(programs.size() == 5);
    for (qsizetype i = 0; i < assigned.size(); ++i)
    {
        const QJsonObject shader = assigned.at(i).toObject();
        const QJsonObject program = programs.at(programs.size() - assigned.size() + i).toObject();
        CHECK(shader.value(QStringLiteral("program")) == program.value(QStringLiteral("id")));
        CHECK(shader.value(QStringLiteral("stage")) == program.value(QStringLiteral("stage")));
        const QString source = program.value(QStringLiteral("source")).toString();
        CHECK(document.GetDraft(source).contains("ShaderMain") == true);
        if (program.value(QStringLiteral("stage")).toString() == QStringLiteral("ray_generation"))
        {
            CHECK(document.GetDraft(source).contains("in ShaderMainResources resources") == true);
            CHECK(document.GetDraft(source).contains("#include \"graph_resources.luslh\"") == true);
            CHECK(program.contains(QStringLiteral("graph_resources")) == false);
        }
        CHECK(QFileInfo::exists(QDir(package).filePath(source)) == false);
    }
    REQUIRE(document.Undo() == true);
    CHECK(document.GetDraft(ROOT_GRAPH) == originalGraph);
    CHECK(document.GetDraft(manifestFile) == originalManifest);
    CHECK(document.GetFiles() == originalFiles);
    REQUIRE(document.Redo() == true);
    CHECK(document.GetDraft(ROOT_GRAPH) == createdGraph);
    CHECK(document.GetDraft(manifestFile) == createdManifest);
    CHECK(document.GetFiles() == createdFiles);
    QStringList saved;
    REQUIRE(document.Save(saved) == RenderGraphDocumentStatus::Ok);
    RenderGraphDocument reloaded;
    REQUIRE(reloaded.Load(package, ROOT_GRAPH) == RenderGraphDocumentStatus::Ok);
    for (const QString& file : createdFiles)
    {
        CHECK(reloaded.GetDraft(file) == document.GetDraft(file));
    }
    // Undo after publication removes both new files on the next explicit Save.
    REQUIRE(document.Undo() == true);
    REQUIRE(document.Save(saved) == RenderGraphDocumentStatus::Ok);
    for (const QString& file : createdFiles)
    {
        if (originalFiles.contains(file) == false)
        {
            CHECK(QFileInfo::exists(QDir(package).filePath(file)) == false);
        }
    }
}

TEST_CASE("pipeline shader creation rejects conflicts without partial drafts",
          "[editor][render-graph][pipeline][shader-creation]")
{
    constexpr qsizetype PROFILE_COUNT = 4;
    QTemporaryDir project;
    const QString package = MakePackage(project);
    RenderGraphDocument document;
    REQUIRE(document.Load(package, ROOT_GRAPH) == RenderGraphDocumentStatus::Ok);
    QJsonObject node = MakePipelineNode(QStringLiteral("ComputePipeline"), QStringLiteral("work"));
    REQUIRE(document.AddNode(ROOT_GRAPH, DEFAULT_CONFIGURATION, node) == RenderGraphDocumentStatus::Ok);
    QJsonArray shaders{QJsonObject{{QStringLiteral("id"), QStringLiteral("kernel")},
                                   {QStringLiteral("stage"), QStringLiteral("compute")},
                                   {QStringLiteral("program"), QStringLiteral("Kernel")}}};
    RenderGraphDocumentStatus expected = RenderGraphDocumentStatus::InvalidEdit;
    SECTION("case insensitive filename conflict")
    {
        QFile file(QDir(package).filePath(QStringLiteral("kernel.lusl")));
        REQUIRE(file.open(QIODevice::WriteOnly) == true);
        REQUIRE(file.write("// user source\n") > 0);
        file.close();
        // Keep a file in the draft to exercise portable case-insensitive conflict detection.
        RenderGraphDocument loaded;
        REQUIRE(loaded.Load(package, ROOT_GRAPH) == RenderGraphDocumentStatus::Ok);
        document = loaded;
        REQUIRE(document.AddNode(ROOT_GRAPH, DEFAULT_CONFIGURATION, node) == RenderGraphDocumentStatus::Ok);
        expected = RenderGraphDocumentStatus::Conflict;
    }
    SECTION("supported artifact limit")
    {
        const QString manifestFile = QStringLiteral("main.lushader.json");
        QJsonObject manifest = QJsonDocument::fromJson(document.GetDraft(manifestFile)).object();
        QJsonObject budgets = manifest.value(QStringLiteral("budgets")).toObject();
        QJsonArray programs = manifest.value(QStringLiteral("programs")).toArray();
        constexpr qsizetype PROGRAM_COUNT_AT_ARTIFACT_LIMIT = MAX_SHADER_ARTIFACTS / PROFILE_COUNT;
        while (programs.size() < PROGRAM_COUNT_AT_ARTIFACT_LIMIT)
        {
            QJsonObject program = programs.at(0).toObject();
            program.insert(QStringLiteral("id"), QStringLiteral("Existing%1").arg(programs.size()));
            programs.append(program);
        }
        manifest.insert(QStringLiteral("programs"), programs);
        manifest.insert(QStringLiteral("profiles"),
                        QJsonArray{QStringLiteral("metal"),
                                   QStringLiteral("wgsl"),
                                   QStringLiteral("spirv"),
                                   QStringLiteral("glsl")});
        budgets.insert(QStringLiteral("programs"), PROGRAM_COUNT_AT_ARTIFACT_LIMIT);
        budgets.insert(QStringLiteral("artifacts"), PROGRAM_COUNT_AT_ARTIFACT_LIMIT * PROFILE_COUNT);
        manifest.insert(QStringLiteral("budgets"), budgets);
        REQUIRE(document.SetText(manifestFile, EncodeCanonicalJson(manifest)) == RenderGraphDocumentStatus::Ok);
        expected = RenderGraphDocumentStatus::Capacity;
    }
    SECTION("missing target profiles")
    {
        const QString manifestFile = QStringLiteral("main.lushader.json");
        QJsonObject manifest = QJsonDocument::fromJson(document.GetDraft(manifestFile)).object();
        manifest.insert(QStringLiteral("profiles"), QJsonArray{});
        REQUIRE(document.SetText(manifestFile, EncodeCanonicalJson(manifest)) == RenderGraphDocumentStatus::Ok);
        expected = RenderGraphDocumentStatus::Malformed;
    }
    SECTION("file appears on disk after load")
    {
        QFile file(QDir(package).filePath(QStringLiteral("Kernel.lusl")));
        REQUIRE(file.open(QIODevice::WriteOnly) == true);
        REQUIRE(file.write("// external source\n") > 0);
        expected = RenderGraphDocumentStatus::Conflict;
    }
    SECTION("malformed manifest")
    {
        REQUIRE(document.SetText(QStringLiteral("main.lushader.json"), QByteArray("{broken")) ==
                RenderGraphDocumentStatus::Ok);
        expected = RenderGraphDocumentStatus::Malformed;
    }
    SECTION("wrong existing program stage")
    {
        QJsonObject shader = shaders.at(0).toObject();
        shader.insert(QStringLiteral("program"), QStringLiteral("Geometry"));
        shaders.replace(0, shader);
    }
    SECTION("invalid name after a valid new source")
    {
        QJsonObject invalid = shaders.at(0).toObject();
        invalid.insert(QStringLiteral("id"), QStringLiteral("invalid"));
        invalid.insert(QStringLiteral("program"), QStringLiteral("../Escape"));
        shaders.append(invalid);
    }
    SECTION("duplicate shader identity")
    {
        shaders.append(shaders.at(0));
    }
    SECTION("connected port removed after preparing new sources")
    {
        const QString manifestFile = QStringLiteral("main.lushader.json");
        QJsonObject manifest = QJsonDocument::fromJson(document.GetDraft(manifestFile)).object();
        const qsizetype programCount = manifest.value(QStringLiteral("programs")).toArray().size();
        QJsonObject budgets = manifest.value(QStringLiteral("budgets")).toObject();
        budgets.insert(QStringLiteral("programs"), programCount);
        budgets.insert(QStringLiteral("artifacts"), programCount * 2);
        manifest.insert(QStringLiteral("budgets"), budgets);
        REQUIRE(document.SetText(manifestFile, EncodeCanonicalJson(manifest)) == RenderGraphDocumentStatus::Ok);
        node.insert(QStringLiteral("inputs"),
                    QJsonArray{QJsonObject{{QStringLiteral("id"), QStringLiteral("image")},
                                           {QStringLiteral("type"), QStringLiteral("ColorTexture")},
                                           {QStringLiteral("required"), true}}});
        REQUIRE(document.ReplaceNode(ROOT_GRAPH, DEFAULT_CONFIGURATION, node) == RenderGraphDocumentStatus::Ok);
        REQUIRE(document.Connect(ROOT_GRAPH,
                                 DEFAULT_CONFIGURATION,
                                 QStringLiteral("color.texture"),
                                 QStringLiteral("work.image")) == RenderGraphDocumentStatus::Ok);
        node.insert(QStringLiteral("inputs"), QJsonArray{});
    }
    node.insert(QStringLiteral("shaders"), shaders);
    const QByteArray graph = document.GetDraft(ROOT_GRAPH);
    const QByteArray manifest = document.GetDraft(QStringLiteral("main.lushader.json"));
    const QStringList files = document.GetFiles();
    const uint64 revision = document.GetRevision();
    QString error;
    CHECK(document.ApplyPipeline(ROOT_GRAPH, DEFAULT_CONFIGURATION, node, &error) == expected);
    if (expected == RenderGraphDocumentStatus::Capacity)
    {
        CHECK(error.contains(QStringLiteral("main.lushader.json")) == true);
        CHECK(error.contains(QStringLiteral("%1 programs across %2 target profiles")
                                 .arg(MAX_SHADER_ARTIFACTS / PROFILE_COUNT + 1)
                                 .arg(PROFILE_COUNT)) == true);
        CHECK(error.contains(QStringLiteral("supported limit of %1 target artifacts").arg(MAX_SHADER_ARTIFACTS)) ==
              true);
    }
    CHECK(document.GetRevision() == revision);
    CHECK(document.GetFiles() == files);
    CHECK(document.GetDraft(ROOT_GRAPH) == graph);
    CHECK(document.GetDraft(QStringLiteral("main.lushader.json")) == manifest);
}

TEST_CASE("pipeline shader creation reuses programs and preserves edited sources",
          "[editor][render-graph][pipeline][shader-creation]")
{
    QTemporaryDir project;
    const QString package = MakePackage(project);
    RenderGraphDocument document;
    REQUIRE(document.Load(package, ROOT_GRAPH) == RenderGraphDocumentStatus::Ok);
    QJsonObject node = MakePipelineNode(QStringLiteral("GraphicsPipeline"), QStringLiteral("work"));
    REQUIRE(document.AddNode(ROOT_GRAPH, DEFAULT_CONFIGURATION, node) == RenderGraphDocumentStatus::Ok);
    const QJsonArray shaders{QJsonObject{{QStringLiteral("id"), QStringLiteral("vertex")},
                                         {QStringLiteral("stage"), QStringLiteral("vertex")},
                                         {QStringLiteral("program"), QStringLiteral("NewVertex")}},
                             QJsonObject{{QStringLiteral("id"), QStringLiteral("fragment")},
                                         {QStringLiteral("stage"), QStringLiteral("fragment")},
                                         {QStringLiteral("program"), QStringLiteral("NewFragment")}}};
    node.insert(QStringLiteral("shaders"), shaders);
    REQUIRE(document.ApplyPipeline(ROOT_GRAPH, DEFAULT_CONFIGURATION, node) == RenderGraphDocumentStatus::Ok);
    const QString source = QStringLiteral("NewVertex.lusl");
    REQUIRE(document.SetText(source, QByteArray("// authored replacement\n")) == RenderGraphDocumentStatus::Ok);
    const QByteArray manifest = document.GetDraft(QStringLiteral("main.lushader.json"));
    // Reuse the registered programs on a different pipeline without creating files.
    node.insert(QStringLiteral("id"), QStringLiteral("other"));
    REQUIRE(document.AddNode(ROOT_GRAPH,
                             DEFAULT_CONFIGURATION,
                             MakePipelineNode(QStringLiteral("GraphicsPipeline"), QStringLiteral("other"))) ==
            RenderGraphDocumentStatus::Ok);
    const QStringList files = document.GetFiles();
    REQUIRE(document.ApplyPipeline(ROOT_GRAPH, DEFAULT_CONFIGURATION, node) == RenderGraphDocumentStatus::Ok);
    CHECK(document.GetFiles() == files);
    CHECK(document.GetDraft(QStringLiteral("main.lushader.json")) == manifest);
    CHECK(document.GetDraft(source) == QByteArray("// authored replacement\n"));
    const uint64 revision = document.GetRevision();
    REQUIRE(document.ApplyPipeline(ROOT_GRAPH, DEFAULT_CONFIGURATION, node) == RenderGraphDocumentStatus::Ok);
    CHECK(document.GetRevision() == revision);
}

TEST_CASE("configuration interface removals repair internal and containing graph links",
          "[editor][render-graph][interface]")
{
    QTemporaryDir project;
    RenderGraphDocument document;
    REQUIRE(document.Load(MakePackage(project), ROOT_GRAPH) == RenderGraphDocumentStatus::Ok);
    const QString configuration = QStringLiteral("ColorAndDepth");
    const QJsonObject record = GetConfiguration(document, LIBRARY, configuration);
    const QJsonArray inputs = record.value(QStringLiteral("inputs")).toArray();
    const QJsonArray outputs = record.value(QStringLiteral("outputs")).toArray();
    const QByteArray original = document.GetDraft(LIBRARY);
    const QByteArray parent = document.GetDraft(ROOT_GRAPH);
    QString error;
    QJsonArray changedInputs = inputs;
    changedInputs.removeAt(0);
    REQUIRE(document.ReplaceConfigurationInterface(LIBRARY, configuration, changedInputs, outputs, error) ==
            RenderGraphDocumentStatus::Ok);
    CHECK(GetConfiguration(document, LIBRARY, configuration).value(QStringLiteral("edges")).toArray().size() == 3);
    CHECK(
        GetConfiguration(document, ROOT_GRAPH, DEFAULT_CONFIGURATION).value(QStringLiteral("edges")).toArray().size() ==
        5);
    REQUIRE(document.Undo() == true);
    CHECK(document.GetDraft(LIBRARY) == original);
    CHECK(document.GetDraft(ROOT_GRAPH) == parent);
    QJsonArray changedOutputs = outputs;
    changedOutputs.removeAt(changedOutputs.size() - 1); // color is consumed by the root Export.
    REQUIRE(document.ReplaceConfigurationInterface(LIBRARY, configuration, inputs, changedOutputs, error) ==
            RenderGraphDocumentStatus::Ok);
    CHECK(
        GetConfiguration(document, ROOT_GRAPH, DEFAULT_CONFIGURATION).value(QStringLiteral("edges")).toArray().size() ==
        5);
    REQUIRE(document.Undo() == true);
    CHECK(document.GetDraft(LIBRARY) == original);
    CHECK(document.GetDraft(ROOT_GRAPH) == parent);
    const uint64 revision = document.GetRevision();
    changedOutputs = outputs;
    QJsonObject output = changedOutputs.at(0).toObject();
    output.insert(QStringLiteral("source"), QStringLiteral("draw.color")); // depth cannot expose color.
    changedOutputs.replace(0, output);
    CHECK(document.ReplaceConfigurationInterface(LIBRARY, configuration, inputs, changedOutputs, error) ==
          RenderGraphDocumentStatus::InvalidEdit);
    changedInputs = inputs;
    changedInputs.append(inputs.at(0));
    CHECK(document.ReplaceConfigurationInterface(LIBRARY, configuration, changedInputs, outputs, error) ==
          RenderGraphDocumentStatus::InvalidEdit);
    CHECK(document.GetRevision() == revision);
    CHECK(document.GetDraft(LIBRARY) == original);

    // Disconnecting and reconnecting a configuration output changes its source, never edges.
    const QString endpoint = QStringLiteral("#outputs.color");
    REQUIRE(document.Disconnect(LIBRARY, configuration, QStringLiteral("draw.color"), endpoint) ==
            RenderGraphDocumentStatus::Ok);
    CHECK(CheckRenderGraphLink(document, LIBRARY, configuration, QStringLiteral("draw.depth"), endpoint).Code ==
          QStringLiteral("TypeMismatch"));
    CHECK(CheckRenderGraphLink(document, LIBRARY, configuration, QStringLiteral("draw.color"), endpoint).IsLegal() ==
          true);
    REQUIRE(document.Connect(LIBRARY, configuration, QStringLiteral("draw.color"), endpoint) ==
            RenderGraphDocumentStatus::Ok);
    CHECK(document.GetDraft(LIBRARY) == original);
    REQUIRE(document.RemoveNode(LIBRARY, configuration, QStringLiteral("draw")) == RenderGraphDocumentStatus::Ok);
    const QJsonArray disconnected =
        GetConfiguration(document, LIBRARY, configuration).value(QStringLiteral("outputs")).toArray();
    CHECK(disconnected.size() == outputs.size());
    for (const QJsonValueConstRef port : disconnected)
    {
        CHECK(port.toObject().value(QStringLiteral("source")).toString().isEmpty() == true);
    }
    REQUIRE(document.Undo() == true);
    CHECK(document.GetDraft(LIBRARY) == original);
}

namespace
{
QString MakeInterfacePackage(const QTemporaryDir& project)
{
    const QString package = project.path();
    const QMap<QString, QByteArray> sources{{QStringLiteral("child.lurender.json"), QByteArrayLiteral(R"JSON({
          "version":2,"id":"Child","default":"Default","configurations":[{
            "id":"Default","inputs":[{"id":"color","type":"ColorTexture"},{"id":"other","type":"ColorTexture"}],
            "outputs":[{"id":"color","type":"ColorTexture","source":"input.color","required":true}],
            "nodes":[{"id":"size","kind":"RenderSize","extent":"Texture"},
                     {"id":"work","kind":"ComputePipeline","inputs":[{"id":"color","type":"ColorTexture"},{"id":"other","type":"ColorTexture"}],"outputs":[]}],
            "edges":[{"from":"input.color","to":"size.texture"},{"from":"input.color","to":"work.color"},
                     {"from":"input.other","to":"work.other"},{"from":"unrelated.missing","to":"work.missing"}]
          }]})JSON")},
                                            {QStringLiteral("caller.lurender.json"), QByteArrayLiteral(R"JSON({
          "version":2,"id":"Caller","default":"Default","configurations":[{
            "id":"Default","inputs":[{"id":"color","type":"ColorTexture"}],
            "outputs":[{"id":"exposed","type":"ColorTexture","source":"first.color","required":true}],
            "nodes":[{"id":"first","kind":"Subgraph","asset":"child.lurender.json","configuration":"Default"},
                     {"id":"second","kind":"Subgraph","asset":"child.lurender.json","configuration":"Default"},
                     {"id":"output","kind":"Export","type":"ColorTexture"},
                     {"id":"size","kind":"RenderSize","extent":"Texture"}],
            "edges":[{"from":"input.color","to":"first.color"},{"from":"first.color","to":"second.color"},
                     {"from":"second.color","to":"output.texture"},{"from":"first.color","to":"size.texture"},
                     {"from":"unrelated.missing","to":"other.missing"}]
          }]})JSON")},
                                            {ROOT_GRAPH, QByteArrayLiteral(R"JSON({
          "version":2,"id":"Root","default":"Default","configurations":[{
            "id":"Default","inputs":[],"outputs":[],
            "nodes":[{"id":"wrapper","kind":"Subgraph","asset":"caller.lurender.json","configuration":"Default"},
                     {"id":"output","kind":"Export","type":"ColorTexture"}],
            "edges":[{"from":"wrapper.exposed","to":"output.texture"}]
          }]})JSON")}};
    for (QMap<QString, QByteArray>::const_iterator source = sources.constBegin(); source != sources.constEnd();
         ++source)
    {
        QFile file(QDir(package).filePath(source.key()));
        REQUIRE(file.open(QIODevice::WriteOnly) == true);
        REQUIRE(file.write(source.value()) == source.value().size());
    }
    return package;
}
QMap<QString, QByteArray> ReadDrafts(const RenderGraphDocument& document)
{
    QMap<QString, QByteArray> drafts;
    for (const QString& file : document.GetFiles())
    {
        drafts.insert(file, document.GetDraft(file));
    }
    return drafts;
}
QJsonArray RenamePorts(const QJsonArray& ports, const QMap<QString, QString>& renames, bool shouldChangeType = false)
{
    QJsonArray result;
    for (const QJsonValueConstRef value : ports)
    {
        QJsonObject port = value.toObject();
        const QString identity = port.value(QStringLiteral("id")).toString();
        port.insert(QStringLiteral("id"), renames.value(identity, identity));
        if (shouldChangeType == true && identity == QStringLiteral("color"))
        {
            port.insert(QStringLiteral("type"), QStringLiteral("DepthTexture"));
        }
        result.append(port);
    }
    return result;
}
} // namespace

TEST_CASE("interface rename previews and repairs every caller with one history entry",
          "[editor][render-graph][interface]")
{
    QTemporaryDir project;
    const QString package = MakeInterfacePackage(project);
    RenderGraphDocument document;
    REQUIRE(document.Load(package, ROOT_GRAPH) == RenderGraphDocumentStatus::Ok);
    const QString child = QStringLiteral("child.lurender.json");
    const QString caller = QStringLiteral("caller.lurender.json");
    // A second saved configuration and a separate source both instantiate the same child.
    QJsonObject graph;
    REQUIRE(document.GetGraph(caller, graph) == true);
    QJsonArray configurations = graph.value(QStringLiteral("configurations")).toArray();
    QJsonObject second = configurations.at(0).toObject();
    second.insert(QStringLiteral("id"), QStringLiteral("Alternative"));
    configurations.append(second);
    graph.insert(QStringLiteral("configurations"), configurations);
    REQUIRE(document.SetText(caller, EncodeCanonicalJson(graph)) == RenderGraphDocumentStatus::Ok);
    REQUIRE(document.SetText(ROOT_GRAPH, EncodeCanonicalJson(graph)) == RenderGraphDocumentStatus::Ok);
    const QMap<QString, QByteArray> original = ReadDrafts(document);
    const QJsonObject record = GetConfiguration(document, child, DEFAULT_CONFIGURATION);
    // Explicit identity maps make swaps unambiguous and apply exactly once.
    const QMap<QString, QString> inputRenames{{QStringLiteral("color"), QStringLiteral("other")},
                                              {QStringLiteral("other"), QStringLiteral("color")}};
    const QMap<QString, QString> outputRenames{{QStringLiteral("color"), QStringLiteral("result")}};
    const QJsonArray inputs = RenamePorts(record.value(QStringLiteral("inputs")).toArray(), inputRenames);
    const QJsonArray outputs = RenamePorts(record.value(QStringLiteral("outputs")).toArray(), outputRenames);
    const uint64 revision = document.GetRevision();
    QStringList repairs;
    QString error;
    REQUIRE(document.PreviewConfigurationInterface(child,
                                                   DEFAULT_CONFIGURATION,
                                                   inputs,
                                                   outputs,
                                                   repairs,
                                                   error,
                                                   inputRenames,
                                                   outputRenames) == RenderGraphDocumentStatus::Ok);
    CHECK(repairs.join(QLatin1Char('\n')).contains(QStringLiteral("Alternative")) == true);
    CHECK(document.GetRevision() == revision);
    CHECK(ReadDrafts(document) == original);
    REQUIRE(document.ReplaceConfigurationInterface(child,
                                                   DEFAULT_CONFIGURATION,
                                                   inputs,
                                                   outputs,
                                                   error,
                                                   inputRenames,
                                                   outputRenames) == RenderGraphDocumentStatus::Ok);
    CHECK(document.GetRevision() == revision + 1);
    const QJsonObject repairedChild = GetConfiguration(document, child, DEFAULT_CONFIGURATION);
    CHECK(repairedChild.value(QStringLiteral("outputs"))
              .toArray()
              .at(0)
              .toObject()
              .value(QStringLiteral("source"))
              .toString() == QStringLiteral("input.other"));
    CHECK(repairedChild.value(QStringLiteral("edges"))
              .toArray()
              .at(0)
              .toObject()
              .value(QStringLiteral("from"))
              .toString() == QStringLiteral("input.other"));
    CHECK(repairedChild.value(QStringLiteral("edges"))
              .toArray()
              .at(2)
              .toObject()
              .value(QStringLiteral("from"))
              .toString() == QStringLiteral("input.color"));
    for (const QString& file : {caller, ROOT_GRAPH})
    {
        for (const QString& configuration : {DEFAULT_CONFIGURATION, QStringLiteral("Alternative")})
        {
            const QJsonObject repaired = GetConfiguration(document, file, configuration);
            const QJsonArray edges = repaired.value(QStringLiteral("edges")).toArray();
            REQUIRE(edges.size() == 5);
            CHECK(edges.at(1).toObject().value(QStringLiteral("from")).toString() == QStringLiteral("first.result"));
            CHECK(edges.at(1).toObject().value(QStringLiteral("to")).toString() == QStringLiteral("second.other"));
            CHECK(edges.at(4).toObject().value(QStringLiteral("from")).toString() ==
                  QStringLiteral("unrelated.missing"));
            CHECK(repaired.value(QStringLiteral("outputs"))
                      .toArray()
                      .at(0)
                      .toObject()
                      .value(QStringLiteral("source"))
                      .toString() == QStringLiteral("first.result"));
        }
    }
    const QMap<QString, QByteArray> repaired = ReadDrafts(document);
    REQUIRE(document.Undo() == true);
    CHECK(ReadDrafts(document) == original);
    REQUIRE(document.Redo() == true);
    CHECK(ReadDrafts(document) == repaired);
    QStringList saved;
    REQUIRE(document.Save(saved) == RenderGraphDocumentStatus::Ok);
    CHECK(saved.size() == 3);
    RenderGraphDocument reopened;
    REQUIRE(reopened.Load(package, ROOT_GRAPH) == RenderGraphDocumentStatus::Ok);
    CHECK(ReadDrafts(reopened) == repaired);
    const uint64 unchanged = document.GetRevision();
    REQUIRE(document.ReplaceConfigurationInterface(child,
                                                   DEFAULT_CONFIGURATION,
                                                   repairedChild.value(QStringLiteral("inputs")).toArray(),
                                                   repairedChild.value(QStringLiteral("outputs")).toArray(),
                                                   error) == RenderGraphDocumentStatus::Ok);
    CHECK(document.GetRevision() == unchanged);
}

TEST_CASE("interface editor retains input identity through swaps and source selection",
          "[editor][render-graph][interface]")
{
    QTemporaryDir project;
    RenderGraphDocument document;
    REQUIRE(document.Load(MakeInterfacePackage(project), ROOT_GRAPH) == RenderGraphDocumentStatus::Ok);
    const QString child = QStringLiteral("child.lurender.json");
    RenderGraphConfigurationEditor editor(document, child, GetConfiguration(document, child, DEFAULT_CONFIGURATION));
    QTableWidget* inputs = editor.findChild<QTableWidget*>(QStringLiteral("configurationInputs"));
    QTableWidget* outputs = editor.findChild<QTableWidget*>(QStringLiteral("configurationOutputs"));
    inputs->item(0, 0)->setText(QStringLiteral("other"));
    inputs->item(1, 0)->setText(QStringLiteral("color"));
    QComboBox* source = qobject_cast<QComboBox*>(outputs->cellWidget(0, 2));
    REQUIRE(source != nullptr);
    CHECK(source->currentText() == QStringLiteral("input.other"));
    CHECK(source->currentData().toString() == QStringLiteral("input.color"));
    source->setCurrentIndex(source->findText(QStringLiteral("input.color")));
    CHECK(source->currentData().toString() == QStringLiteral("input.other"));
    const QString repairs = editor.findChild<QLabel*>(QStringLiteral("configurationInterfaceRepairs"))->text();
    CHECK(repairs.contains(QStringLiteral("input.other to input.color")) == true);
    CHECK(repairs.contains(QStringLiteral("one undo step")) == true);
    QString error;
    REQUIRE(document.ReplaceConfigurationInterface(child,
                                                   DEFAULT_CONFIGURATION,
                                                   editor.GetInputs(),
                                                   editor.GetOutputs(),
                                                   error,
                                                   editor.GetInputRenames(),
                                                   editor.GetOutputRenames()) == RenderGraphDocumentStatus::Ok);
    CHECK(GetConfiguration(document, child, DEFAULT_CONFIGURATION)
              .value(QStringLiteral("outputs"))
              .toArray()
              .at(0)
              .toObject()
              .value(QStringLiteral("source"))
              .toString() == QStringLiteral("input.color"));
}

TEST_CASE("interface type repair preserves compatible uses and outer contracts", "[editor][render-graph][interface]")
{
    QTemporaryDir project;
    RenderGraphDocument document;
    REQUIRE(document.Load(MakeInterfacePackage(project), ROOT_GRAPH) == RenderGraphDocumentStatus::Ok);
    const QString child = QStringLiteral("child.lurender.json");
    const QString caller = QStringLiteral("caller.lurender.json");
    const QMap<QString, QByteArray> original = ReadDrafts(document);
    const QJsonObject record = GetConfiguration(document, child, DEFAULT_CONFIGURATION);
    const QJsonArray inputs = RenamePorts(record.value(QStringLiteral("inputs")).toArray(), {}, true);
    const QJsonArray outputs = RenamePorts(record.value(QStringLiteral("outputs")).toArray(), {}, true);
    QString error;
    REQUIRE(document.ReplaceConfigurationInterface(child, DEFAULT_CONFIGURATION, inputs, outputs, error) ==
            RenderGraphDocumentStatus::Ok);
    const QJsonObject repaired = GetConfiguration(document, child, DEFAULT_CONFIGURATION);
    const QJsonArray internalEdges = repaired.value(QStringLiteral("edges")).toArray();
    REQUIRE(internalEdges.size() == 3);
    CHECK(internalEdges.at(0).toObject().value(QStringLiteral("to")).toString() == QStringLiteral("size.texture"));
    CHECK(repaired.value(QStringLiteral("outputs"))
              .toArray()
              .at(0)
              .toObject()
              .value(QStringLiteral("source"))
              .toString() == QStringLiteral("input.color"));
    const QJsonObject parent = GetConfiguration(document, caller, DEFAULT_CONFIGURATION);
    const QJsonArray parentEdges = parent.value(QStringLiteral("edges")).toArray();
    REQUIRE(parentEdges.size() == 3);
    CHECK(parentEdges.at(0).toObject().value(QStringLiteral("to")).toString() == QStringLiteral("second.color"));
    CHECK(parentEdges.at(1).toObject().value(QStringLiteral("to")).toString() == QStringLiteral("size.texture"));
    const QJsonObject exposed = parent.value(QStringLiteral("outputs")).toArray().at(0).toObject();
    CHECK(exposed.value(QStringLiteral("source")).toString().isEmpty() == true);
    CHECK(exposed.value(QStringLiteral("type")).toString() == QStringLiteral("ColorTexture"));
    CHECK(exposed.value(QStringLiteral("required")).toBool() == true);
    CHECK(document.GetDraft(ROOT_GRAPH) == original.value(ROOT_GRAPH));
    REQUIRE(document.Undo() == true);
    CHECK(ReadDrafts(document) == original);
    // Changing only the output type clears its old incompatible source too.
    REQUIRE(document.ReplaceConfigurationInterface(child,
                                                   DEFAULT_CONFIGURATION,
                                                   record.value(QStringLiteral("inputs")).toArray(),
                                                   outputs,
                                                   error) == RenderGraphDocumentStatus::Ok);
    CHECK(GetConfiguration(document, child, DEFAULT_CONFIGURATION)
              .value(QStringLiteral("outputs"))
              .toArray()
              .at(0)
              .toObject()
              .value(QStringLiteral("source"))
              .toString()
              .isEmpty() == true);
}

TEST_CASE("interface repairs reject ambiguous maps malformed callers and byte overflow atomically",
          "[editor][render-graph][interface]")
{
    QTemporaryDir project;
    RenderGraphDocument document;
    REQUIRE(document.Load(MakeInterfacePackage(project), ROOT_GRAPH) == RenderGraphDocumentStatus::Ok);
    const QString child = QStringLiteral("child.lurender.json");
    const QJsonObject record = GetConfiguration(document, child, DEFAULT_CONFIGURATION);
    const QMap<QString, QString> renames{{QStringLiteral("color"), QStringLiteral("renamed")}};
    const QJsonArray inputs = RenamePorts(record.value(QStringLiteral("inputs")).toArray(), renames);
    const QJsonArray outputs = record.value(QStringLiteral("outputs")).toArray();
    QString error;
    SECTION("ambiguous map")
    {
        const QMap<QString, QByteArray> original = ReadDrafts(document);
        const uint64 revision = document.GetRevision();
        REQUIRE(document.ReplaceConfigurationInterface(child,
                                                       DEFAULT_CONFIGURATION,
                                                       inputs,
                                                       outputs,
                                                       error,
                                                       {{QStringLiteral("color"), QStringLiteral("renamed")},
                                                        {QStringLiteral("other"), QStringLiteral("renamed")}}) ==
                RenderGraphDocumentStatus::InvalidEdit);
        CHECK(ReadDrafts(document) == original);
        CHECK(document.GetRevision() == revision);
    }
    SECTION("old identity cannot be reused for a new port during a rename")
    {
        QJsonArray reused = inputs;
        reused.append(record.value(QStringLiteral("inputs")).toArray().at(0));
        const QMap<QString, QByteArray> original = ReadDrafts(document);
        CHECK(document.ReplaceConfigurationInterface(child, DEFAULT_CONFIGURATION, reused, outputs, error, renames) ==
              RenderGraphDocumentStatus::InvalidEdit);
        CHECK(ReadDrafts(document) == original);
    }
    SECTION("unrelated malformed records remain byte-for-byte unchanged")
    {
        const QByteArray unrelated = QByteArrayLiteral("{\"configurations\":[null,17],\"version\":2}");
        REQUIRE(document.SetText(ROOT_GRAPH, unrelated) == RenderGraphDocumentStatus::Ok);
        REQUIRE(document.ReplaceConfigurationInterface(child, DEFAULT_CONFIGURATION, inputs, outputs, error, renames) ==
                RenderGraphDocumentStatus::Ok);
        CHECK(document.GetDraft(ROOT_GRAPH) == unrelated);
    }
    SECTION("malformed caller")
    {
        REQUIRE(document.SetText(ROOT_GRAPH, QByteArrayLiteral("{")) == RenderGraphDocumentStatus::Ok);
        const QMap<QString, QByteArray> original = ReadDrafts(document);
        const uint64 revision = document.GetRevision();
        QStringList repairs{QStringLiteral("preserved")};
        CHECK(document.PreviewConfigurationInterface(child,
                                                     DEFAULT_CONFIGURATION,
                                                     inputs,
                                                     outputs,
                                                     repairs,
                                                     error,
                                                     renames) == RenderGraphDocumentStatus::Malformed);
        CHECK(repairs == QStringList{QStringLiteral("preserved")});
        CHECK(error.contains(ROOT_GRAPH) == true);
        CHECK(document.ReplaceConfigurationInterface(child, DEFAULT_CONFIGURATION, inputs, outputs, error, renames) ==
              RenderGraphDocumentStatus::Malformed);
        CHECK(ReadDrafts(document) == original);
        CHECK(document.GetRevision() == revision);
    }
    SECTION("byte overflow")
    {
        QJsonObject graph;
        REQUIRE(document.GetGraph(child, graph) == true);
        graph.insert(QStringLiteral("padding"), QString());
        const qsizetype used = QJsonDocument(graph).toJson(QJsonDocument::Compact).size();
        graph.insert(QStringLiteral("padding"), QString(RenderGraphDocument::MAX_FILE_BYTES - used, QLatin1Char('x')));
        REQUIRE(document.SetText(child, QJsonDocument(graph).toJson(QJsonDocument::Compact)) ==
                RenderGraphDocumentStatus::Ok);
        const QMap<QString, QByteArray> original = ReadDrafts(document);
        const uint64 revision = document.GetRevision();
        CHECK(document.ReplaceConfigurationInterface(child, DEFAULT_CONFIGURATION, inputs, outputs, error, renames) ==
              RenderGraphDocumentStatus::Capacity);
        CHECK(ReadDrafts(document) == original);
        CHECK(document.GetRevision() == revision);
    }
    SECTION("remove and add is not guessed as a rename")
    {
        REQUIRE(document.ReplaceConfigurationInterface(child, DEFAULT_CONFIGURATION, inputs, outputs, error) ==
                RenderGraphDocumentStatus::Ok);
        CHECK(GetConfiguration(document, child, DEFAULT_CONFIGURATION)
                  .value(QStringLiteral("outputs"))
                  .toArray()
                  .at(0)
                  .toObject()
                  .value(QStringLiteral("source"))
                  .toString()
                  .isEmpty() == true);
        const QJsonArray edges =
            GetConfiguration(document, QStringLiteral("caller.lurender.json"), DEFAULT_CONFIGURATION)
                .value(QStringLiteral("edges"))
                .toArray();
        CHECK(edges.size() == 3);
    }
}

TEST_CASE("interface repair preview bounds detail text without truncating the transaction",
          "[editor][render-graph][interface]")
{
    QTemporaryDir project;
    RenderGraphDocument document;
    REQUIRE(document.Load(MakeInterfacePackage(project), ROOT_GRAPH) == RenderGraphDocumentStatus::Ok);
    const QString child = QStringLiteral("child.lurender.json");
    QJsonObject graph;
    REQUIRE(document.GetGraph(child, graph) == true);
    QJsonArray configurations = graph.value(QStringLiteral("configurations")).toArray();
    QJsonObject record = configurations.at(0).toObject();
    QJsonArray edges;
    for (int32 index = 0; index < RenderGraphDocument::MAX_EDGES; ++index)
    {
        edges.append(QJsonObject{{QStringLiteral("from"), QStringLiteral("input.color")},
                                 {QStringLiteral("to"), QStringLiteral("work.color")}});
    }
    record.insert(QStringLiteral("edges"), edges);
    configurations.replace(0, record);
    graph.insert(QStringLiteral("configurations"), configurations);
    REQUIRE(document.SetText(child, EncodeCanonicalJson(graph)) == RenderGraphDocumentStatus::Ok);
    QJsonArray inputs = record.value(QStringLiteral("inputs")).toArray();
    inputs.removeAt(0);
    const QJsonArray outputs = record.value(QStringLiteral("outputs")).toArray();
    const QMap<QString, QByteArray> original = ReadDrafts(document);
    QStringList repairs;
    QString error;
    REQUIRE(document.PreviewConfigurationInterface(child, DEFAULT_CONFIGURATION, inputs, outputs, repairs, error) ==
            RenderGraphDocumentStatus::Ok);
    CHECK(repairs.size() == 129);
    CHECK(repairs.last().contains(QStringLiteral("additional repairs")) == true);
    CHECK(ReadDrafts(document) == original);
    REQUIRE(document.ReplaceConfigurationInterface(child, DEFAULT_CONFIGURATION, inputs, outputs, error) ==
            RenderGraphDocumentStatus::Ok);
    CHECK(GetConfiguration(document, child, DEFAULT_CONFIGURATION).value(QStringLiteral("edges")).toArray().isEmpty() ==
          true);
    REQUIRE(document.Undo() == true);
    CHECK(ReadDrafts(document) == original);
}

TEST_CASE("configuration interfaces enforce graph version types and bounded unique names",
          "[editor][render-graph][interface]")
{
    QTemporaryDir project;
    RenderGraphDocument document;
    REQUIRE(document.Load(MakePackage(project), ROOT_GRAPH) == RenderGraphDocumentStatus::Ok);
    REQUIRE(document.CreateSubgraph(ROOT_GRAPH,
                                    DEFAULT_CONFIGURATION,
                                    QStringLiteral("Custom"),
                                    QStringLiteral("Custom")) == RenderGraphDocumentStatus::Ok);
    const QString library = QStringLiteral("Custom.lurender.json");
    const QJsonObject input{{QStringLiteral("id"), QStringLiteral("resource")},
                            {QStringLiteral("type"), QStringLiteral("Buffer")}};
    const QJsonObject output{{QStringLiteral("id"), QStringLiteral("resource")},
                             {QStringLiteral("type"), QStringLiteral("Buffer")},
                             {QStringLiteral("source"), QStringLiteral("input.resource")},
                             {QStringLiteral("required"), false}};
    QString error;
    CHECK(document.ReplaceConfigurationInterface(library, DEFAULT_CONFIGURATION, {input}, {output}, error) ==
          RenderGraphDocumentStatus::InvalidEdit);
    // Adding a v2 pipeline upgrades the graph and permits its extended interface types.
    REQUIRE(document.AddNode(library,
                             DEFAULT_CONFIGURATION,
                             MakePipelineNode(QStringLiteral("RayTracingPipeline"), QStringLiteral("trace"))) ==
            RenderGraphDocumentStatus::Ok);
    REQUIRE(document.ReplaceConfigurationInterface(library, DEFAULT_CONFIGURATION, {input}, {output}, error) ==
            RenderGraphDocumentStatus::Ok);
    RenderGraphConfigurationEditor editor(document,
                                          library,
                                          GetConfiguration(document, library, DEFAULT_CONFIGURATION));
    CHECK(editor.GetInputs() == QJsonArray{input});
    CHECK(editor.GetOutputs() == QJsonArray{output});
    QTableWidget* inputTable = editor.findChild<QTableWidget*>(QStringLiteral("configurationInputs"));
    REQUIRE(inputTable != nullptr);
    inputTable->item(0, 0)->setText(QStringLiteral("renamed"));
    CHECK(editor.GetOutputs() == QJsonArray{output}); // Filtering must retain the source until explicitly changed.
    inputTable->item(0, 0)->setText(QStringLiteral("resource"));
    const QByteArray previous = document.GetDraft(library);
    const uint64 revision = document.GetRevision();
    QJsonArray tooMany;
    for (int32 i = 0; i <= MAX_CONFIGURATION_PORTS; ++i)
    {
        QJsonObject port = input;
        port.insert(QStringLiteral("id"), QStringLiteral("port") + QString::number(i));
        tooMany.append(port);
    }
    CHECK(document.ReplaceConfigurationInterface(library, DEFAULT_CONFIGURATION, tooMany, {}, error) ==
          RenderGraphDocumentStatus::InvalidEdit);
    QJsonObject invalid = input;
    invalid.insert(QStringLiteral("id"), QStringLiteral("name\n"));
    CHECK(document.ReplaceConfigurationInterface(library, DEFAULT_CONFIGURATION, {invalid}, {}, error) ==
          RenderGraphDocumentStatus::InvalidEdit);
    CHECK(document.GetRevision() == revision);
    CHECK(document.GetDraft(library) == previous);
}

TEST_CASE("writable resources create paired ports and automatic target associations",
          "[editor][render-graph][pipeline]")
{
    for (const QString& kind :
         {QStringLiteral("GraphicsPipeline"), QStringLiteral("ComputePipeline"), QStringLiteral("RayTracingPipeline")})
    {
        RenderGraphPipelineEditor editor(MakePipelineNode(kind, QStringLiteral("work")));
        QJsonObject applied;
        QObject::connect(&editor, &RenderGraphPipelineEditor::Edited, &editor, [&applied](const QJsonObject& node) {
            applied = node;
        });
        QPushButton* add = editor.findChild<QPushButton*>(QStringLiteral("renderGraphAdd_outputs"));
        QTableWidget* resources = editor.findChild<QTableWidget*>(QStringLiteral("outputs"));
        REQUIRE(add != nullptr);
        REQUIRE(resources != nullptr);
        CHECK(resources->property("fields").toStringList().contains(QStringLiteral("target")) == false);
        add->click();
        resources->item(0, 0)->setText(QStringLiteral("color"));
        REQUIRE(applied.isEmpty() == false);
        const QJsonObject input = applied.value(QStringLiteral("inputs")).toArray().at(0).toObject();
        const QJsonObject output = applied.value(QStringLiteral("outputs")).toArray().at(0).toObject();
        CHECK(input.value(QStringLiteral("id")).toString() == QStringLiteral("color"));
        CHECK(output.value(QStringLiteral("target")) == input.value(QStringLiteral("id")));
        CHECK(output.value(QStringLiteral("type")) == input.value(QStringLiteral("type")));
        QTemporaryDir project;
        RenderGraphDocument document;
        REQUIRE(document.Load(MakePackage(project), ROOT_GRAPH) == RenderGraphDocumentStatus::Ok);
        REQUIRE(document.AddNode(ROOT_GRAPH, DEFAULT_CONFIGURATION, MakePipelineNode(kind, QStringLiteral("work"))) ==
                RenderGraphDocumentStatus::Ok);
        REQUIRE(document.ReplaceNode(ROOT_GRAPH, DEFAULT_CONFIGURATION, applied) == RenderGraphDocumentStatus::Ok);
        REQUIRE(document.Undo() == true);
        REQUIRE(document.Redo() == true);
        QStringList saved;
        REQUIRE(document.Save(saved) == RenderGraphDocumentStatus::Ok);
        RenderGraphDocument reloaded;
        REQUIRE(reloaded.Load(QDir(project.path()).filePath(QStringLiteral("graphs")), ROOT_GRAPH) ==
                RenderGraphDocumentStatus::Ok);
        CHECK(reloaded.GetDraft(ROOT_GRAPH) == document.GetDraft(ROOT_GRAPH));
        QComboBox* type = qobject_cast<QComboBox*>(resources->cellWidget(0, 1));
        REQUIRE(type != nullptr);
        type->setCurrentText(QStringLiteral("DepthTexture"));
        CHECK(applied.value(QStringLiteral("outputs")).toArray().at(0).toObject().value(QStringLiteral("format")) ==
              QStringLiteral("Depth32Float"));
        CHECK(applied.value(QStringLiteral("inputs")).toArray().at(0).toObject().value(QStringLiteral("type")) ==
              QStringLiteral("DepthTexture"));
        QPushButton* remove = editor.findChild<QPushButton*>(QStringLiteral("renderGraphRemove_outputs"));
        REQUIRE(remove != nullptr);
        remove->click();
        CHECK(applied.value(QStringLiteral("inputs")).toArray().isEmpty() == true);
        CHECK(applied.value(QStringLiteral("outputs")).toArray().isEmpty() == true);
    }
}

TEST_CASE("paired resources preserve legacy endpoint names and align on the canvas", "[editor][render-graph][pipeline]")
{
    QTemporaryDir project;
    RenderGraphDocument document;
    REQUIRE(document.Load(MakePackage(project), ROOT_GRAPH) == RenderGraphDocumentStatus::Ok);
    const QString configuration = QStringLiteral("ColorAndDepth");
    const QJsonObject original =
        GetConfiguration(document, LIBRARY, configuration).value(QStringLiteral("nodes")).toArray().at(0).toObject();
    QJsonObject node;
    const QJsonObject manifest =
        QJsonDocument::fromJson(document.GetDraft(QStringLiteral("main.lushader.json"))).object();
    REQUIRE(MigrateRasterNode(original, manifest, node) == true);
    QJsonArray outputs = node.value(QStringLiteral("outputs")).toArray();
    QJsonObject output = outputs.at(0).toObject();
    output.insert(QStringLiteral("id"), QStringLiteral("depthResult"));
    outputs.replace(0, output);
    node.insert(QStringLiteral("outputs"), outputs);
    RenderGraphPipelineEditor editor(node);
    QJsonObject applied;
    QObject::connect(&editor, &RenderGraphPipelineEditor::Edited, &editor, [&applied](const QJsonObject& candidate) {
        applied = candidate;
    });
    QTableWidget* unchangedResources = editor.findChild<QTableWidget*>(QStringLiteral("outputs"));
    REQUIRE(unchangedResources != nullptr);
    QComboBox* load = qobject_cast<QComboBox*>(unchangedResources->cellWidget(0, 3));
    REQUIRE(load != nullptr);
    const QString originalLoad = load->currentText();
    load->setCurrentText(originalLoad == QStringLiteral("Clear") ? QStringLiteral("Load") : QStringLiteral("Clear"));
    load->setCurrentText(originalLoad);
    CHECK(applied == node);
    QTableWidget* resources = editor.findChild<QTableWidget*>(QStringLiteral("outputs"));
    REQUIRE(resources != nullptr);
    CHECK(resources->item(0, 0)->toolTip().contains(QStringLiteral("Input port: depth")) == true);
    REQUIRE(document.RemoveNode(LIBRARY, configuration, QStringLiteral("draw")) == RenderGraphDocumentStatus::Ok);
    REQUIRE(document.AddNode(LIBRARY, configuration, applied) == RenderGraphDocumentStatus::Ok);
    RenderGraphCanvas canvas(document);
    canvas.ShowConfiguration(LIBRARY, configuration);
    CHECK(canvas.GetPortPosition(QStringLiteral("draw.depth"), false).y() ==
          canvas.GetPortPosition(QStringLiteral("draw.depthResult"), true).y());
    CHECK(canvas.GetPortPosition(QStringLiteral("draw.color"), false).y() ==
          canvas.GetPortPosition(QStringLiteral("draw.color"), true).y());
}

TEST_CASE("paired resource validation identifies duplicate ports and preserves drafts",
          "[editor][render-graph][pipeline]")
{
    RenderGraphPipelineEditor editor(MakePipelineNode(QStringLiteral("ComputePipeline"), QStringLiteral("work")));
    QJsonObject applied;
    QObject::connect(&editor, &RenderGraphPipelineEditor::Edited, &editor, [&applied](const QJsonObject& node) {
        applied = node;
    });
    QPushButton* add = editor.findChild<QPushButton*>(QStringLiteral("renderGraphAdd_outputs"));
    QTableWidget* resources = editor.findChild<QTableWidget*>(QStringLiteral("outputs"));
    QLabel* error = editor.findChild<QLabel*>(QStringLiteral("renderGraphPipelineError"));
    REQUIRE(add != nullptr);
    REQUIRE(resources != nullptr);
    REQUIRE(error != nullptr);
    add->click();
    add->click();
    const QJsonObject lastValid = applied;
    resources->item(1, 0)->setText(QStringLiteral("resource"));
    CHECK(applied == lastValid);
    CHECK(error->text().contains(QStringLiteral("resource")) == true);
    CHECK(error->text().contains(QStringLiteral("unique name")) == true);
    resources->item(1, 0)->setText(QStringLiteral("invalid name"));
    CHECK(applied == lastValid);
    CHECK(error->text().contains(QStringLiteral("starting with a letter")) == true);
    resources->item(1, 0)->setText(QString());
    CHECK(applied == lastValid);
    resources->item(1, 0)->setText(QStringLiteral("other"));
    CHECK(applied.isEmpty() == false);
    CHECK(error->text().isEmpty() == true);
}

TEST_CASE("same-name writable ports repair a stale target on a completed edit", "[editor][render-graph][pipeline]")
{
    QJsonObject node = MakePipelineNode(QStringLiteral("RayTracingPipeline"), QStringLiteral("trace"));
    node.insert(QStringLiteral("inputs"),
                QJsonArray{QJsonObject{{QStringLiteral("id"), QStringLiteral("color")},
                                       {QStringLiteral("type"), QStringLiteral("ColorTexture")},
                                       {QStringLiteral("required"), true}}});
    node.insert(QStringLiteral("outputs"),
                QJsonArray{QJsonObject{{QStringLiteral("id"), QStringLiteral("color")},
                                       {QStringLiteral("type"), QStringLiteral("ColorTexture")},
                                       {QStringLiteral("target"), QStringLiteral("input")},
                                       {QStringLiteral("format"), QStringLiteral("RGBA8Unorm")},
                                       {QStringLiteral("load"), QStringLiteral("Clear")},
                                       {QStringLiteral("store"), QStringLiteral("Store")}}});
    const QJsonObject original = node;
    RenderGraphPipelineEditor editor(node);
    QJsonObject applied;
    QObject::connect(&editor, &RenderGraphPipelineEditor::Edited, &editor, [&applied](const QJsonObject& candidate) {
        applied = candidate;
    });
    CHECK(node == original);
    CHECK(applied.isEmpty() == true);
    QTableWidget* resources = editor.findChild<QTableWidget*>(QStringLiteral("outputs"));
    REQUIRE(resources != nullptr);
    QComboBox* load = qobject_cast<QComboBox*>(resources->cellWidget(0, 3));
    REQUIRE(load != nullptr);
    load->setCurrentText(QStringLiteral("Load"));
    CHECK(applied.value(QStringLiteral("inputs")) == node.value(QStringLiteral("inputs")));
    CHECK(applied.value(QStringLiteral("outputs")).toArray().at(0).toObject().value(QStringLiteral("target")) ==
          QStringLiteral("color"));
}

TEST_CASE("shader renames and stage changes preserve one source per assignment",
          "[editor][render-graph][pipeline][shader-creation]")
{
    QTemporaryDir project;
    const QString package = MakePackage(project);
    RenderGraphDocument document;
    REQUIRE(document.Load(package, ROOT_GRAPH) == RenderGraphDocumentStatus::Ok);
    const QString manifestFile = QStringLiteral("main.lushader.json");
    const qsizetype initialFiles = document.GetFiles().size();
    QJsonObject node = MakePipelineNode(QStringLiteral("RayTracingPipeline"), QStringLiteral("trace"));
    REQUIRE(document.AddNode(ROOT_GRAPH, DEFAULT_CONFIGURATION, node) == RenderGraphDocumentStatus::Ok);
    QJsonArray shaders{QJsonObject{{QStringLiteral("id"), QStringLiteral("shader")},
                                   {QStringLiteral("stage"), QStringLiteral("ray_generation")},
                                   {QStringLiteral("program"), QStringLiteral("Program")}}};
    node.insert(QStringLiteral("shaders"), shaders);
    REQUIRE(document.ApplyPipeline(ROOT_GRAPH, DEFAULT_CONFIGURATION, node) == RenderGraphDocumentStatus::Ok);
    const QString originalSource = QStringLiteral("trace_shader.lusl");
    REQUIRE(document.GetFiles().contains(originalSource) == true);
    QStringList saved;
    REQUIRE(document.Save(saved) == RenderGraphDocumentStatus::Ok);
    const QByteArray authored("// authored lighting function: preserve this text\n");
    REQUIRE(document.SetText(originalSource, authored) == RenderGraphDocumentStatus::Ok);
    QJsonObject shader = shaders.at(0).toObject();
    shader.insert(QStringLiteral("program"), QStringLiteral("Shader_trace_shader"));
    shader.insert(QStringLiteral("id"), QStringLiteral("raygen"));
    shaders.replace(0, shader);
    node.insert(QStringLiteral("shaders"), shaders);
    REQUIRE(document.ApplyPipeline(ROOT_GRAPH, DEFAULT_CONFIGURATION, node) == RenderGraphDocumentStatus::Ok);
    const QString renamedSource = QStringLiteral("trace_raygen.lusl");
    CHECK(document.GetFiles().contains(originalSource) == false);
    CHECK(document.GetDraft(renamedSource) == authored);
    CHECK(document.GetFiles().size() == initialFiles + 1);
    REQUIRE(document.Undo() == true);
    CHECK(document.GetDraft(originalSource) == authored);
    CHECK(document.GetFiles().contains(renamedSource) == false);
    REQUIRE(document.Redo() == true);
    REQUIRE(document.Save(saved) == RenderGraphDocumentStatus::Ok);
    CHECK(QFileInfo::exists(QDir(package).filePath(originalSource)) == false);
    CHECK(QFileInfo::exists(QDir(package).filePath(renamedSource)) == true);
    // A stage edit updates the same manifest entry and preserves authored code.
    shader.insert(QStringLiteral("program"), QStringLiteral("Shader_trace_raygen"));
    shader.insert(QStringLiteral("stage"), QStringLiteral("miss"));
    shaders.replace(0, shader);
    node.insert(QStringLiteral("shaders"), shaders);
    REQUIRE(document.ApplyPipeline(ROOT_GRAPH, DEFAULT_CONFIGURATION, node) == RenderGraphDocumentStatus::Ok);
    CHECK(document.GetDraft(renamedSource) == authored);
    CHECK(document.GetFiles().size() == initialFiles + 1);
    const QJsonArray programs =
        QJsonDocument::fromJson(document.GetDraft(manifestFile)).object().value(QStringLiteral("programs")).toArray();
    const QJsonObject program = programs.last().toObject();
    CHECK(program.value(QStringLiteral("id")).toString() == QStringLiteral("Shader_trace_raygen"));
    CHECK(program.value(QStringLiteral("stage")).toString() == QStringLiteral("miss"));
    CHECK(program.value(QStringLiteral("input")).toString() == QStringLiteral("Ray"));
    // Renaming Program explicitly moves the existing source as well.
    shader.insert(QStringLiteral("program"), QStringLiteral("SkyMiss"));
    shaders.replace(0, shader);
    node.insert(QStringLiteral("shaders"), shaders);
    REQUIRE(document.ApplyPipeline(ROOT_GRAPH, DEFAULT_CONFIGURATION, node) == RenderGraphDocumentStatus::Ok);
    CHECK(document.GetFiles().contains(renamedSource) == false);
    CHECK(document.GetDraft(QStringLiteral("SkyMiss.lusl")) == authored);
    REQUIRE(document.Save(saved) == RenderGraphDocumentStatus::Ok);
    RenderGraphDocument reloaded;
    REQUIRE(reloaded.Load(package, ROOT_GRAPH) == RenderGraphDocumentStatus::Ok);
    CHECK(reloaded.GetFiles() == document.GetFiles());
    CHECK(reloaded.GetDraft(manifestFile) == document.GetDraft(manifestFile));
}

TEST_CASE("shader edits reclaim only untouched unused generated sources",
          "[editor][render-graph][pipeline][shader-creation]")
{
    QTemporaryDir project;
    const QString package = MakePackage(project);
    RenderGraphDocument document;
    REQUIRE(document.Load(package, ROOT_GRAPH) == RenderGraphDocumentStatus::Ok);
    QJsonObject node = MakePipelineNode(QStringLiteral("RayTracingPipeline"), QStringLiteral("trace"));
    REQUIRE(document.AddNode(ROOT_GRAPH, DEFAULT_CONFIGURATION, node) == RenderGraphDocumentStatus::Ok);
    QJsonArray shaders;
    for (const QString& identity :
         {QStringLiteral("raygen"), QStringLiteral("closestHit"), QStringLiteral("unused"), QStringLiteral("authored")})
    {
        shaders.append(QJsonObject{{QStringLiteral("id"), identity},
                                   {QStringLiteral("stage"), QStringLiteral("ray_generation")},
                                   {QStringLiteral("program"), QStringLiteral("Program")}});
    }
    node.insert(QStringLiteral("shaders"), shaders);
    REQUIRE(document.ApplyPipeline(ROOT_GRAPH, DEFAULT_CONFIGURATION, node) == RenderGraphDocumentStatus::Ok);
    const QString retained = QStringLiteral("trace_authored.lusl");
    REQUIRE(document.SetText(retained, QByteArray("// custom work must survive\n")) == RenderGraphDocumentStatus::Ok);
    const QJsonArray assigned = GetConfiguration(document, ROOT_GRAPH, DEFAULT_CONFIGURATION)
                                    .value(QStringLiteral("nodes"))
                                    .toArray()
                                    .last()
                                    .toObject()
                                    .value(QStringLiteral("shaders"))
                                    .toArray();
    node.insert(QStringLiteral("shaders"), QJsonArray{assigned.at(0), assigned.at(1)});
    const QStringList before = document.GetFiles();
    REQUIRE(document.ApplyPipeline(ROOT_GRAPH, DEFAULT_CONFIGURATION, node) == RenderGraphDocumentStatus::Ok);
    CHECK(document.GetFiles().size() == before.size() - 1);
    CHECK(document.GetFiles().contains(QStringLiteral("trace_unused.lusl")) == false);
    CHECK(document.GetDraft(retained) == QByteArray("// custom work must survive\n"));
    REQUIRE(document.Undo() == true);
    CHECK(document.GetFiles() == before);
    REQUIRE(document.Redo() == true);
    QStringList saved;
    REQUIRE(document.Save(saved) == RenderGraphDocumentStatus::Ok);
    const uint64 revision = document.GetRevision();
    REQUIRE(document.ApplyPipeline(ROOT_GRAPH, DEFAULT_CONFIGURATION, node) == RenderGraphDocumentStatus::Ok);
    CHECK(document.GetRevision() == revision);
}

TEST_CASE("shared shader renames update all assignments and protect stages and external files",
          "[editor][render-graph][pipeline][shader-creation]")
{
    QTemporaryDir project;
    const QString package = MakePackage(project);
    RenderGraphDocument document;
    REQUIRE(document.Load(package, ROOT_GRAPH) == RenderGraphDocumentStatus::Ok);
    QJsonObject node = MakePipelineNode(QStringLiteral("RayTracingPipeline"), QStringLiteral("trace"));
    REQUIRE(document.AddNode(ROOT_GRAPH, DEFAULT_CONFIGURATION, node) == RenderGraphDocumentStatus::Ok);
    QJsonObject shader{{QStringLiteral("id"), QStringLiteral("callback")},
                       {QStringLiteral("stage"), QStringLiteral("ray_generation")},
                       {QStringLiteral("program"), QStringLiteral("CameraRay")}};
    node.insert(QStringLiteral("shaders"), QJsonArray{shader});
    REQUIRE(document.ApplyPipeline(ROOT_GRAPH, DEFAULT_CONFIGURATION, node) == RenderGraphDocumentStatus::Ok);
    QJsonObject other = node;
    other.insert(QStringLiteral("id"), QStringLiteral("other"));
    REQUIRE(document.AddNode(ROOT_GRAPH, DEFAULT_CONFIGURATION, other) == RenderGraphDocumentStatus::Ok);
    shader.insert(QStringLiteral("stage"), QStringLiteral("miss"));
    node.insert(QStringLiteral("shaders"), QJsonArray{shader});
    const uint64 revision = document.GetRevision();
    CHECK(document.ApplyPipeline(ROOT_GRAPH, DEFAULT_CONFIGURATION, node) == RenderGraphDocumentStatus::InvalidEdit);
    CHECK(document.GetRevision() == revision);
    shader.insert(QStringLiteral("stage"), QStringLiteral("ray_generation"));
    shader.insert(QStringLiteral("program"), QStringLiteral("RenamedRay"));
    node.insert(QStringLiteral("shaders"), QJsonArray{shader});
    SECTION("shared references")
    {
        REQUIRE(document.ApplyPipeline(ROOT_GRAPH, DEFAULT_CONFIGURATION, node) == RenderGraphDocumentStatus::Ok);
        const QJsonArray nodes =
            GetConfiguration(document, ROOT_GRAPH, DEFAULT_CONFIGURATION).value(QStringLiteral("nodes")).toArray();
        CHECK(nodes.at(nodes.size() - 2).toObject().value(QStringLiteral("shaders")) == QJsonArray{shader});
        CHECK(nodes.last().toObject().value(QStringLiteral("shaders")) == QJsonArray{shader});
        CHECK(document.GetFiles().contains(QStringLiteral("CameraRay.lusl")) == false);
        CHECK(document.GetFiles().contains(QStringLiteral("RenamedRay.lusl")) == true);
    }
    SECTION("external destination")
    {
        QFile external(QDir(package).filePath(QStringLiteral("RenamedRay.lusl")));
        REQUIRE(external.open(QIODevice::WriteOnly) == true);
        REQUIRE(external.write("// external file\n") > 0);
        external.close();
        CHECK(document.ApplyPipeline(ROOT_GRAPH, DEFAULT_CONFIGURATION, node) == RenderGraphDocumentStatus::Conflict);
        CHECK(document.GetRevision() == revision);
    }
    SECTION("external source changes before Save")
    {
        QStringList saved;
        REQUIRE(document.Save(saved) == RenderGraphDocumentStatus::Ok);
        REQUIRE(document.ApplyPipeline(ROOT_GRAPH, DEFAULT_CONFIGURATION, node) == RenderGraphDocumentStatus::Ok);
        QFile external(QDir(package).filePath(QStringLiteral("CameraRay.lusl")));
        REQUIRE(external.open(QIODevice::WriteOnly) == true);
        REQUIRE(external.write("// changed in external editor\n") > 0);
        external.close();
        CHECK(document.Save(saved) == RenderGraphDocumentStatus::Conflict);
        CHECK(QFileInfo::exists(QDir(package).filePath(QStringLiteral("RenamedRay.lusl"))) == false);
    }
}

TEST_CASE("renaming a registered shader updates techniques and keeps an authored file name",
          "[editor][render-graph][pipeline][shader-creation]")
{
    QTemporaryDir project;
    RenderGraphDocument document;
    const QDir package(MakePackage(project));
    REQUIRE(document.Load(package.path(), ROOT_GRAPH) == RenderGraphDocumentStatus::Ok);
    const QString original = QStringLiteral("main_shaders/geometry.slang");
    const QByteArray source = document.GetDraft(original);
    const QString consumer = QStringLiteral("main_shaders/color.slang");
    const QByteArray consumerBytes("#include \"geometry.slang\"\n// keep this comment\n");
    REQUIRE(document.SetText(consumer, consumerBytes) == RenderGraphDocumentStatus::Ok);
    QJsonObject node = MakePipelineNode(QStringLiteral("GraphicsPipeline"), QStringLiteral("work"));
    REQUIRE(document.AddNode(ROOT_GRAPH, DEFAULT_CONFIGURATION, node) == RenderGraphDocumentStatus::Ok);
    QJsonObject shader{{QStringLiteral("id"), QStringLiteral("vertex")},
                       {QStringLiteral("stage"), QStringLiteral("vertex")},
                       {QStringLiteral("program"), QStringLiteral("Geometry")}};
    node.insert(QStringLiteral("shaders"), QJsonArray{shader});
    REQUIRE(document.ApplyPipeline(ROOT_GRAPH, DEFAULT_CONFIGURATION, node) == RenderGraphDocumentStatus::Ok);
    shader.insert(QStringLiteral("program"), QStringLiteral("CustomGeometry"));
    node.insert(QStringLiteral("shaders"), QJsonArray{shader});
    REQUIRE(document.ApplyPipeline(ROOT_GRAPH, DEFAULT_CONFIGURATION, node) == RenderGraphDocumentStatus::Ok);
    const QJsonObject manifest =
        QJsonDocument::fromJson(document.GetDraft(QStringLiteral("main.lushader.json"))).object();
    for (const QJsonValueConstRef technique : manifest.value(QStringLiteral("techniques")).toArray())
    {
        CHECK(technique.toObject().value(QStringLiteral("vertex")).toString() == QStringLiteral("CustomGeometry"));
    }
    bool hasProgram = false;
    for (const QJsonValueConstRef value : manifest.value(QStringLiteral("programs")).toArray())
    {
        const QJsonObject program = value.toObject();
        if (program.value(QStringLiteral("id")).toString() == QStringLiteral("CustomGeometry"))
        {
            hasProgram = true;
            CHECK(program.value(QStringLiteral("source")).toString() == original);
        }
    }
    CHECK(hasProgram == true);
    // The author named this file, so the program rename leaves it and its includes alone.
    CHECK(document.GetDraft(original) == source);
    CHECK(document.GetDraft(consumer) == consumerBytes);
    REQUIRE(document.Undo() == true);
    CHECK(document.GetDraft(original) == source);
}

namespace
{
QString FindProgramSource(const RenderGraphDocument& document, const QString& program)
{
    const QJsonArray programs = QJsonDocument::fromJson(document.GetDraft(QStringLiteral("main.lushader.json")))
                                    .object()
                                    .value(QStringLiteral("programs"))
                                    .toArray();
    for (const QJsonValueConstRef value : programs)
    {
        if (value.toObject().value(QStringLiteral("id")).toString() == program)
        {
            return value.toObject().value(QStringLiteral("source")).toString();
        }
    }
    return {};
}

void WritePackageFile(const QDir& package, const QString& file, const QByteArray& bytes)
{
    REQUIRE(QDir().mkpath(QFileInfo(package.filePath(file)).absolutePath()) == true);
    QFile output(package.filePath(file));
    REQUIRE(output.open(QIODevice::WriteOnly) == true);
    REQUIRE(output.write(bytes) == bytes.size());
}
} // namespace

TEST_CASE("moving a shader file updates programs, Buffer structs and includes in one undo step",
          "[editor][render-graph][pipeline][shader-move]")
{
    QTemporaryDir project;
    RenderGraphDocument document;
    const QDir package(MakePackage(project));
    const QString interop = QStringLiteral("main_shaders/interop.luslh");
    WritePackageFile(package, interop, QByteArrayLiteral("extern slang \"geometry.slang\" {}\n"));
    const QString consumer = QStringLiteral("main_shaders/color.slang");
    // CRLF, a trailing comment and an unrelated include survive byte for byte.
    WritePackageFile(package,
                     consumer,
                     QByteArray("#include \"depth.slang\"\r\n#include \"geometry.slang\" // vertex\r\n"));
    REQUIRE(document.Load(package.path(), ROOT_GRAPH) == RenderGraphDocumentStatus::Ok);
    const QString original = QStringLiteral("main_shaders/geometry.slang");
    const QString destination = QStringLiteral("main_shaders/raster/vertex_geometry.slang");
    const QByteArray source = document.GetDraft(original);
    QJsonObject buffer{{QStringLiteral("id"), QStringLiteral("records")},
                       {QStringLiteral("kind"), QStringLiteral("Buffer")},
                       {QStringLiteral("bytes"), 256},
                       {QStringLiteral("shader_struct"),
                        QJsonObject{{QStringLiteral("source"), original},
                                    {QStringLiteral("type"), QStringLiteral("Record")},
                                    {QStringLiteral("count"), 4}}}};
    REQUIRE(document.AddNode(ROOT_GRAPH, DEFAULT_CONFIGURATION, buffer) == RenderGraphDocumentStatus::Ok);
    const QStringList filesBefore = document.GetFiles();
    QString error;
    REQUIRE(document.MoveShaderSource(original, destination, error) == RenderGraphDocumentStatus::Ok);
    CHECK(error.isEmpty() == true);
    CHECK(document.GetFiles().contains(original) == false);
    CHECK(document.GetDraft(destination) == source);
    CHECK(FindProgramSource(document, QStringLiteral("Geometry")) == destination);
    CHECK(GetNode(document, QStringLiteral("records"))
              .value(QStringLiteral("shader_struct"))
              .toObject()
              .value(QStringLiteral("source"))
              .toString() == destination);
    CHECK(document.GetDraft(consumer) ==
          QByteArray("#include \"depth.slang\"\r\n#include \"raster/vertex_geometry.slang\" // vertex\r\n"));
    CHECK(document.GetDraft(interop) == QByteArrayLiteral("extern slang \"raster/vertex_geometry.slang\" {}\n"));
    CHECK(QString::fromUtf8(document.GetHistory().GetUndoNameOrNull()) == QStringLiteral("Move Shader File"));
    REQUIRE(document.Undo() == true);
    CHECK(document.GetFiles() == filesBefore);
    CHECK(document.GetDraft(original) == source);
    CHECK(FindProgramSource(document, QStringLiteral("Geometry")) == original);
    REQUIRE(document.Redo() == true);
    QStringList saved;
    REQUIRE(document.Save(saved) == RenderGraphDocumentStatus::Ok);
    CHECK(QFileInfo::exists(package.filePath(original)) == false);
    CHECK(QFileInfo::exists(package.filePath(destination)) == true);
    RenderGraphDocument reloaded;
    REQUIRE(reloaded.Load(package.path(), ROOT_GRAPH) == RenderGraphDocumentStatus::Ok);
    CHECK(reloaded.GetFiles() == document.GetFiles());
    CHECK(reloaded.GetDraft(consumer) == document.GetDraft(consumer));
}

TEST_CASE("moving a shader file rewrites its own includes and renames in place",
          "[editor][render-graph][pipeline][shader-move]")
{
    QTemporaryDir project;
    RenderGraphDocument document;
    const QDir package(MakePackage(project));
    const QString lighting = QStringLiteral("lighting.lusl");
    WritePackageFile(package,
                     lighting,
                     QByteArray("#include \"scene_shader.luslh\"\n#include \"main_shaders/shared.luslh\"\n"));
    WritePackageFile(package, QStringLiteral("main_shaders/shared.luslh"), QByteArray("#pragma once\n"));
    REQUIRE(document.Load(package.path(), ROOT_GRAPH) == RenderGraphDocumentStatus::Ok);
    QString error;
    const QString destination = QStringLiteral("main_shaders/lighting.lusl");
    REQUIRE(document.MoveShaderSource(lighting, destination, error) == RenderGraphDocumentStatus::Ok);
    // The SDK header keeps its name; the package header is now beside the file.
    CHECK(document.GetDraft(destination) == QByteArray("#include \"scene_shader.luslh\"\n#include \"shared.luslh\"\n"));
    const QString renamed = QStringLiteral("main_shaders/direct_lighting.lusl");
    REQUIRE(document.MoveShaderSource(destination, renamed, error) == RenderGraphDocumentStatus::Ok);
    CHECK(QString::fromUtf8(document.GetHistory().GetUndoNameOrNull()) == QStringLiteral("Rename Shader File"));
    CHECK(document.GetDraft(renamed).contains("#include \"shared.luslh\"") == true);
    const uint64 revision = document.GetRevision();
    REQUIRE(document.MoveShaderSource(renamed, renamed, error) == RenderGraphDocumentStatus::Ok);
    CHECK(document.GetRevision() == revision);
}

TEST_CASE("rejected shader moves name the repair and leave the draft unchanged",
          "[editor][render-graph][pipeline][shader-move]")
{
    QTemporaryDir project;
    RenderGraphDocument document;
    const QDir package(MakePackage(project));
    const QString consumer = QStringLiteral("main_shaders/color.slang");
    WritePackageFile(package, consumer, QByteArray("#include \"geometry.slang\"\n"));
    REQUIRE(document.Load(package.path(), ROOT_GRAPH) == RenderGraphDocumentStatus::Ok);
    // A file that appears on disk after load is not in the draft but still occupies the path.
    WritePackageFile(package, QStringLiteral("main_shaders/late.slang"), QByteArray("// appeared later\n"));
    const QString depth = QStringLiteral("main_shaders/depth.slang");
    const uint64 revision = document.GetRevision();
    struct RejectedMove final
    {
        QString Source;
        QString Destination;
        RenderGraphDocumentStatus Status;
        QString Repair;
    };
    const RejectedMove moves[] = {
        {consumer,
         QStringLiteral("main_shaders/raster/color.slang"),
         RenderGraphDocumentStatus::InvalidEdit,
         QStringLiteral("same folder or below")},
        {QStringLiteral("main_shaders/geometry.slang"),
         QStringLiteral("geometry.slang"),
         RenderGraphDocumentStatus::InvalidEdit,
         QStringLiteral("main_shaders/color.slang")},
        {depth,
         QStringLiteral("main_shaders/color.slang"),
         RenderGraphDocumentStatus::Conflict,
         QStringLiteral("already exists")},
        {depth,
         QStringLiteral("main_shaders/Color.slang"),
         RenderGraphDocumentStatus::Conflict,
         QStringLiteral("already exists")},
        {depth,
         QStringLiteral("main_shaders/late.slang"),
         RenderGraphDocumentStatus::Conflict,
         QStringLiteral("on disk")},
        {depth,
         QStringLiteral("main_shaders/depth.lusl"),
         RenderGraphDocumentStatus::InvalidEdit,
         QStringLiteral("suffix")},
        {depth, QStringLiteral("../depth.slang"), RenderGraphDocumentStatus::InvalidEdit, QStringLiteral("'..'")},
        {depth,
         QStringLiteral(".hidden/depth.slang"),
         RenderGraphDocumentStatus::InvalidEdit,
         QStringLiteral("leading dot")},
        {depth, QStringLiteral("wrapper.slang"), RenderGraphDocumentStatus::InvalidEdit, QStringLiteral("reserved")},
        {depth,
         QStringLiteral("main_shaders/Depth.slang"),
         RenderGraphDocumentStatus::Conflict,
         QStringLiteral("letter case")},
        {QStringLiteral("main.lushader.json"),
         QStringLiteral("main_shaders/main.lushader.json"),
         RenderGraphDocumentStatus::InvalidEdit,
         QStringLiteral(".lusl")},
    };
    for (const RejectedMove& move : moves)
    {
        INFO(move.Source.toStdString() + " -> " + move.Destination.toStdString());
        QString error;
        CHECK(document.MoveShaderSource(move.Source, move.Destination, error) == move.Status);
        CHECK(error.contains(move.Repair) == true);
        CHECK(document.GetRevision() == revision);
    }
}

TEST_CASE("new shader programs go to the chosen folder with readable generated names",
          "[editor][render-graph][pipeline][shader-creation]")
{
    QTemporaryDir project;
    const QString package = MakePackage(project);
    RenderGraphDocument document;
    REQUIRE(document.Load(package, ROOT_GRAPH) == RenderGraphDocumentStatus::Ok);
    QJsonObject node = MakePipelineNode(QStringLiteral("ComputePipeline"), QStringLiteral("edges"));
    REQUIRE(document.AddNode(ROOT_GRAPH, DEFAULT_CONFIGURATION, node) == RenderGraphDocumentStatus::Ok);
    QJsonObject shader{{QStringLiteral("id"), QStringLiteral("edges")},
                       {QStringLiteral("stage"), QStringLiteral("compute")},
                       {QStringLiteral("program"), QStringLiteral("Program")}};
    node.insert(QStringLiteral("shaders"), QJsonArray{shader});
    QString error;
    const uint64 revision = document.GetRevision();
    CHECK(document.ApplyPipeline(ROOT_GRAPH,
                                 DEFAULT_CONFIGURATION,
                                 node,
                                 &error,
                                 RenderGraphShaderLanguage::Lusl,
                                 QStringLiteral("../outside")) == RenderGraphDocumentStatus::InvalidEdit);
    CHECK(error.contains(QStringLiteral("package folder")) == true);
    CHECK(document.GetRevision() == revision);
    REQUIRE(document.ApplyPipeline(ROOT_GRAPH,
                                   DEFAULT_CONFIGURATION,
                                   node,
                                   &error,
                                   RenderGraphShaderLanguage::Lusl,
                                   QStringLiteral("passes/edges")) == RenderGraphDocumentStatus::Ok);
    // The row repeats the node's name, so neither the program nor the file repeats it.
    CHECK(GetNode(document, QStringLiteral("edges"))
              .value(QStringLiteral("shaders"))
              .toArray()
              .at(0)
              .toObject()
              .value(QStringLiteral("program"))
              .toString() == QStringLiteral("Shader_edges"));
    const QString source = QStringLiteral("passes/edges/edges.lusl");
    CHECK(FindProgramSource(document, QStringLiteral("Shader_edges")) == source);
    CHECK(document.GetFiles().contains(source) == true);
    QStringList saved;
    REQUIRE(document.Save(saved) == RenderGraphDocumentStatus::Ok);
    CHECK(QFileInfo::exists(QDir(package).filePath(source)) == true);
    // A program rename moves the generated file within its folder.
    shader.insert(QStringLiteral("program"), QStringLiteral("EdgeTable"));
    node = GetNode(document, QStringLiteral("edges"));
    node.insert(QStringLiteral("shaders"), QJsonArray{shader});
    REQUIRE(document.ApplyPipeline(ROOT_GRAPH, DEFAULT_CONFIGURATION, node, &error) == RenderGraphDocumentStatus::Ok);
    CHECK(FindProgramSource(document, QStringLiteral("EdgeTable")) == QStringLiteral("passes/edges/EdgeTable.lusl"));
    // Once the author names the file, later program renames keep it.
    REQUIRE(document.MoveShaderSource(QStringLiteral("passes/edges/EdgeTable.lusl"),
                                      QStringLiteral("passes/edge_table.lusl"),
                                      error) == RenderGraphDocumentStatus::Ok);
    shader.insert(QStringLiteral("program"), QStringLiteral("EdgeTableKernel"));
    node = GetNode(document, QStringLiteral("edges"));
    node.insert(QStringLiteral("shaders"), QJsonArray{shader});
    REQUIRE(document.ApplyPipeline(ROOT_GRAPH, DEFAULT_CONFIGURATION, node, &error) == RenderGraphDocumentStatus::Ok);
    CHECK(FindProgramSource(document, QStringLiteral("EdgeTableKernel")) == QStringLiteral("passes/edge_table.lusl"));
}

TEST_CASE("ray state defaults are automatic and explicit overrides survive reset undo and save",
          "[editor][render-graph][pipeline]")
{
    QJsonObject node = MakePipelineNode(QStringLiteral("RayTracingPipeline"), QStringLiteral("trace"));
    CHECK(node.value(QStringLiteral("state")).toObject().isEmpty() == true);
    RenderGraphPipelineEditor automatic(node);
    QGroupBox* defaultAdvanced = automatic.findChild<QGroupBox*>(QStringLiteral("renderGraphRayAdvanced"));
    REQUIRE(defaultAdvanced != nullptr);
    CHECK(defaultAdvanced->isChecked() == false);
    node.insert(QStringLiteral("state"),
                QJsonObject{{QStringLiteral("max_recursion"), 1},
                            {QStringLiteral("payload_bytes"), 0},
                            {QStringLiteral("attribute_bytes"), 0}});
    QTemporaryDir project;
    const QString package = MakePackage(project);
    RenderGraphDocument document;
    REQUIRE(document.Load(package, ROOT_GRAPH) == RenderGraphDocumentStatus::Ok);
    REQUIRE(document.AddNode(ROOT_GRAPH, DEFAULT_CONFIGURATION, node) == RenderGraphDocumentStatus::Ok);
    const QByteArray original = document.GetDraft(ROOT_GRAPH);
    RenderGraphPipelineEditor editor(node);
    QJsonObject applied;
    QObject::connect(&editor,
                     &RenderGraphPipelineEditor::Edited,
                     &editor,
                     [&document, &applied](const QJsonObject& candidate) {
                         applied = candidate;
                         REQUIRE(document.ReplaceNode(ROOT_GRAPH, DEFAULT_CONFIGURATION, candidate) ==
                                 RenderGraphDocumentStatus::Ok);
                     });
    QGroupBox* advanced = editor.findChild<QGroupBox*>(QStringLiteral("renderGraphRayAdvanced"));
    QSpinBox* attributes = editor.findChild<QSpinBox*>(QStringLiteral("renderGraphRay_attribute_bytes"));
    QPushButton* reset = editor.findChild<QPushButton*>(QStringLiteral("renderGraphRayAutomatic"));
    REQUIRE(advanced != nullptr);
    REQUIRE(attributes != nullptr);
    REQUIRE(reset != nullptr);
    CHECK(advanced->isChecked() == true);
    CHECK(attributes->value() == 0); // Opening must preserve the old invalid value until the author resets it.
    advanced->setChecked(false);
    CHECK(document.GetDraft(ROOT_GRAPH) == original);
    const uint64 revision = document.GetRevision();
    reset->click();
    CHECK(document.GetRevision() == revision + 1);
    CHECK(applied.value(QStringLiteral("state")).toObject().isEmpty() == true);
    CHECK(attributes->value() == attributes->minimum());
    CHECK(advanced->isChecked() == false);
    REQUIRE(document.Undo() == true);
    CHECK(document.GetDraft(ROOT_GRAPH) == original);
    REQUIRE(document.Redo() == true);
    QStringList saved;
    REQUIRE(document.Save(saved) == RenderGraphDocumentStatus::Ok);
    RenderGraphDocument reloaded;
    REQUIRE(reloaded.Load(package, ROOT_GRAPH) == RenderGraphDocumentStatus::Ok);
    CHECK(reloaded.GetDraft(ROOT_GRAPH) == document.GetDraft(ROOT_GRAPH));
    advanced->setChecked(true);
    constexpr int32 TRIANGLE_ATTRIBUTE_BYTES = 8;
    attributes->setValue(TRIANGLE_ATTRIBUTE_BYTES);
    CHECK(applied.value(QStringLiteral("state")).toObject() ==
          QJsonObject{{QStringLiteral("attribute_bytes"), TRIANGLE_ATTRIBUTE_BYTES}});
    attributes->setValue(attributes->minimum());
    CHECK(applied.value(QStringLiteral("state")).toObject().isEmpty() == true);
}

namespace
{
QJsonObject MakeCompleteRayPipeline(const QString& identity)
{
    QJsonObject node = MakePipelineNode(QStringLiteral("RayTracingPipeline"), identity);
    QJsonArray shaders;
    for (const QString& stage :
         {QStringLiteral("ray_generation"), QStringLiteral("miss"), QStringLiteral("closest_hit")})
    {
        shaders.append(QJsonObject{{QStringLiteral("id"), stage},
                                   {QStringLiteral("stage"), stage},
                                   {QStringLiteral("program"), QStringLiteral("Program")}});
    }
    node.insert(QStringLiteral("shaders"), shaders);
    return node;
}
QJsonObject GetRayTechnique(const RenderGraphDocument& document)
{
    const QJsonObject manifest =
        QJsonDocument::fromJson(document.GetDraft(QStringLiteral("main.lushader.json"))).object();
    for (const QJsonValueConstRef value : manifest.value(QStringLiteral("techniques")).toArray())
    {
        if (value.toObject().value(QStringLiteral("id")) == QStringLiteral("RendererTriangles.RayTracing"))
        {
            return value.toObject();
        }
    }
    return {};
}
} // namespace

TEST_CASE("scene query budgets edit only the shared manifest and survive history and save",
          "[editor][render-graph][pipeline][query-budgets]")
{
    QTemporaryDir project;
    const QString package = MakePackage(project);
    const QString manifestFile = QStringLiteral("main.lushader.json");
    RenderGraphDocument document;
    REQUIRE(document.Load(package, ROOT_GRAPH) == RenderGraphDocumentStatus::Ok);
    const QJsonObject node = MakeCompleteRayPipeline(QStringLiteral("trace"));
    REQUIRE(document.AddNode(ROOT_GRAPH, DEFAULT_CONFIGURATION, node) == RenderGraphDocumentStatus::Ok);
    REQUIRE(document.ApplyPipeline(ROOT_GRAPH, DEFAULT_CONFIGURATION, node) == RenderGraphDocumentStatus::Ok);
    RenderGraphSceneQueryBudgets originalBudgets;
    REQUIRE(document.GetSceneQueryBudgets(originalBudgets) == true);
    CHECK(originalBudgets.SurfaceQueries == 1);
    CHECK(originalBudgets.VisibilityQueries == 1);
    // An existing optional interface field must survive budget changes.
    QJsonObject manifest = QJsonDocument::fromJson(document.GetDraft(manifestFile)).object();
    QJsonArray techniques = manifest.value(QStringLiteral("techniques")).toArray();
    QJsonObject technique = techniques.last().toObject();
    QJsonObject interface = technique.value(QStringLiteral("scene_interface")).toObject();
    interface.insert(QStringLiteral("local_payload_bytes"), 256);
    technique.insert(QStringLiteral("scene_interface"), interface);
    techniques.replace(techniques.size() - 1, technique);
    manifest.insert(QStringLiteral("techniques"), techniques);
    REQUIRE(document.SetText(manifestFile, EncodeCanonicalJson(manifest)) == RenderGraphDocumentStatus::Ok);
    QStringList saved;
    REQUIRE(document.Save(saved) == RenderGraphDocumentStatus::Ok);
    QMap<QString, QByteArray> originalFiles;
    for (const QString& file : document.GetFiles())
    {
        originalFiles.insert(file, document.GetDraft(file));
    }
    const uint64 revision = document.GetRevision();
    QString error;
    REQUIRE(document.SetSceneQueryBudgets(originalBudgets, error) == RenderGraphDocumentStatus::Ok);
    CHECK(document.GetRevision() == revision);
    const RenderGraphSceneQueryBudgets edited
    {
        .SurfaceQueries = 2,
        .VisibilityQueries = 0,
    };
    REQUIRE(document.SetSceneQueryBudgets(edited, error) == RenderGraphDocumentStatus::Ok);
    CHECK(error.isEmpty() == true);
    CHECK(document.GetRevision() == revision + 1);
    CHECK(document.GetFiles() == originalFiles.keys());
    for (QMap<QString, QByteArray>::const_iterator file = originalFiles.constBegin(); file != originalFiles.constEnd();
         ++file)
    {
        if (file.key() != manifestFile)
        {
            CHECK(document.GetDraft(file.key()) == file.value());
        }
        CHECK(document.GetSaved(file.key()) == file.value());
    }
    const QJsonObject editedInterface = GetRayTechnique(document).value(QStringLiteral("scene_interface")).toObject();
    QJsonObject expectedInterface = interface;
    expectedInterface.insert(QStringLiteral("surface_queries"), edited.SurfaceQueries);
    expectedInterface.insert(QStringLiteral("visibility_queries"), edited.VisibilityQueries);
    CHECK(editedInterface == expectedInterface);
    const QByteArray editedManifest = document.GetDraft(manifestFile);
    REQUIRE(document.Undo() == true);
    CHECK(document.GetDraft(manifestFile) == originalFiles.value(manifestFile));
    REQUIRE(document.Redo() == true);
    CHECK(document.GetDraft(manifestFile) == editedManifest);
    REQUIRE(document.Save(saved) == RenderGraphDocumentStatus::Ok);
    RenderGraphDocument reloaded;
    REQUIRE(reloaded.Load(package, ROOT_GRAPH) == RenderGraphDocumentStatus::Ok);
    RenderGraphSceneQueryBudgets reloadedBudgets;
    REQUIRE(reloaded.GetSceneQueryBudgets(reloadedBudgets) == true);
    CHECK(reloadedBudgets.SurfaceQueries == edited.SurfaceQueries);
    CHECK(reloadedBudgets.VisibilityQueries == edited.VisibilityQueries);
    CHECK(reloaded.GetDraft(manifestFile) == editedManifest);
}

TEST_CASE("scene query budget validation preserves sources and rejects ambiguous interfaces",
          "[editor][render-graph][pipeline][query-budgets]")
{
    QTemporaryDir project;
    RenderGraphDocument document;
    REQUIRE(document.Load(MakePackage(project), ROOT_GRAPH) == RenderGraphDocumentStatus::Ok);
    const QJsonObject node = MakeCompleteRayPipeline(QStringLiteral("trace"));
    REQUIRE(document.AddNode(ROOT_GRAPH, DEFAULT_CONFIGURATION, node) == RenderGraphDocumentStatus::Ok);
    REQUIRE(document.ApplyPipeline(ROOT_GRAPH, DEFAULT_CONFIGURATION, node) == RenderGraphDocumentStatus::Ok);
    RenderGraphSceneQueryBudgets budgets;
    REQUIRE(document.GetSceneQueryBudgets(budgets) == true);
    SECTION("out-of-range surface queries")
    {
        budgets.SurfaceQueries = RenderGraphSceneQueryBudgets::MAX_SURFACE_QUERIES + 1;
    }
    SECTION("zero surface queries")
    {
        budgets.SurfaceQueries = 0;
    }
    SECTION("out-of-range visibility queries")
    {
        budgets.VisibilityQueries = RenderGraphSceneQueryBudgets::MAX_VISIBILITY_QUERIES + 1;
    }
    SECTION("negative visibility queries")
    {
        budgets.VisibilityQueries = -1;
    }
    SECTION("duplicate shared technique")
    {
        const QString manifestFile = QStringLiteral("main.lushader.json");
        QJsonObject manifest = QJsonDocument::fromJson(document.GetDraft(manifestFile)).object();
        QJsonArray techniques = manifest.value(QStringLiteral("techniques")).toArray();
        techniques.append(GetRayTechnique(document));
        manifest.insert(QStringLiteral("techniques"), techniques);
        REQUIRE(document.SetText(manifestFile, EncodeCanonicalJson(manifest)) == RenderGraphDocumentStatus::Ok);
        RenderGraphSceneQueryBudgets preserved{ .SurfaceQueries = 2, .VisibilityQueries = 0 };
        CHECK(document.GetSceneQueryBudgets(preserved) == false);
        CHECK(preserved.SurfaceQueries == 2);
        CHECK(preserved.VisibilityQueries == 0);
    }
    SECTION("legacy interface")
    {
        const QString manifestFile = QStringLiteral("main.lushader.json");
        QJsonObject manifest = QJsonDocument::fromJson(document.GetDraft(manifestFile)).object();
        QJsonArray techniques = manifest.value(QStringLiteral("techniques")).toArray();
        QJsonObject technique = techniques.last().toObject();
        technique.remove(QStringLiteral("scene_interface"));
        techniques.replace(techniques.size() - 1, technique);
        manifest.insert(QStringLiteral("techniques"), techniques);
        REQUIRE(document.SetText(manifestFile, EncodeCanonicalJson(manifest)) == RenderGraphDocumentStatus::Ok);
        CHECK(document.GetSceneQueryBudgets(budgets) == false);
    }
    const uint64 revision = document.GetRevision();
    QMap<QString, QByteArray> originalFiles;
    for (const QString& file : document.GetFiles())
    {
        originalFiles.insert(file, document.GetDraft(file));
    }
    QString error;
    CHECK(document.SetSceneQueryBudgets(budgets, error) == RenderGraphDocumentStatus::InvalidEdit);
    CHECK(error.isEmpty() == false);
    CHECK(document.GetRevision() == revision);
    CHECK(document.GetFiles() == originalFiles.keys());
    for (QMap<QString, QByteArray>::const_iterator file = originalFiles.constBegin(); file != originalFiles.constEnd();
         ++file)
    {
        CHECK(document.GetDraft(file.key()) == file.value());
    }
}

TEST_CASE("scene query budget controls commit complete edits within admitted limits",
          "[editor][render-graph][pipeline][query-budgets]")
{
    const QJsonObject node = MakeCompleteRayPipeline(QStringLiteral("trace"));
    const RenderGraphSceneQueryBudgets budgets;
    RenderGraphPipelineEditor editor(node);
    editor.AddSceneQueryBudgets(budgets);
    QSpinBox* surfaceOrNull = editor.findChild<QSpinBox*>(QStringLiteral("renderGraphSurfaceQueries"));
    QSpinBox* visibilityOrNull = editor.findChild<QSpinBox*>(QStringLiteral("renderGraphVisibilityQueries"));
    REQUIRE(surfaceOrNull != nullptr);
    REQUIRE(visibilityOrNull != nullptr);
    CHECK(surfaceOrNull->minimum() == RenderGraphSceneQueryBudgets::MIN_SURFACE_QUERIES);
    CHECK(surfaceOrNull->maximum() == RenderGraphSceneQueryBudgets::MAX_SURFACE_QUERIES);
    CHECK(visibilityOrNull->minimum() == RenderGraphSceneQueryBudgets::MIN_VISIBILITY_QUERIES);
    CHECK(visibilityOrNull->maximum() == RenderGraphSceneQueryBudgets::MAX_VISIBILITY_QUERIES);
    int32 edits = 0;
    int32 nodeEdits = 0;
    RenderGraphSceneQueryBudgets proposed;
    QObject::connect(&editor,
                     &RenderGraphPipelineEditor::SceneQueryBudgetsEdited,
                     &editor,
                     [&edits, &proposed](const RenderGraphSceneQueryBudgets& candidate) {
                         ++edits;
                         proposed = candidate;
                     });
    QObject::connect(&editor, &RenderGraphPipelineEditor::Edited, &editor, [&nodeEdits](const QJsonObject&) {
        ++nodeEdits;
    });
    surfaceOrNull->setValue(2);
    CHECK(edits == 0);
    REQUIRE(QMetaObject::invokeMethod(surfaceOrNull, "editingFinished") == true);
    CHECK(edits == 1);
    CHECK(proposed.SurfaceQueries == 2);
    CHECK(proposed.VisibilityQueries == 1);
    visibilityOrNull->setValue(0);
    REQUIRE(QMetaObject::invokeMethod(visibilityOrNull, "editingFinished") == true);
    CHECK(edits == 2);
    CHECK(proposed.VisibilityQueries == 0);
    CHECK(nodeEdits == 0);
}

TEST_CASE("completing an imported ray pipeline registers its technique in the same undo step",
          "[editor][render-graph][pipeline][technique]")
{
    QTemporaryDir project;
    const QString package = MakePackage(project);
    RenderGraphDocument document;
    REQUIRE(document.Load(package, ROOT_GRAPH) == RenderGraphDocumentStatus::Ok);
    QJsonObject node = MakeCompleteRayPipeline(QStringLiteral("trace"));
    REQUIRE(document.AddNode(LIBRARY,
                             QStringLiteral("ColorAndDepth"),
                             MakePipelineNode(QStringLiteral("RayTracingPipeline"), QStringLiteral("trace"))) ==
            RenderGraphDocumentStatus::Ok);
    const QByteArray originalManifest = document.GetDraft(QStringLiteral("main.lushader.json"));
    const QStringList originalFiles = document.GetFiles();
    const uint64 revision = document.GetRevision();
    REQUIRE(document.ApplyPipeline(LIBRARY, QStringLiteral("ColorAndDepth"), node) == RenderGraphDocumentStatus::Ok);
    CHECK(document.GetRevision() == revision + 1);
    const QJsonObject technique = GetRayTechnique(document);
    REQUIRE(technique.isEmpty() == false);
    CHECK(technique.value(QStringLiteral("configuration")) == QStringLiteral("RayTracing"));
    constexpr int32 TRIANGLE_ATTRIBUTE_BYTES = 8;
    CHECK(technique.value(QStringLiteral("recipes"))
              .toArray()
              .at(0)
              .toObject()
              .value(QStringLiteral("attribute_bytes"))
              .toInt() == TRIANGLE_ATTRIBUTE_BYTES);
    const QJsonArray nodes =
        GetConfiguration(document, LIBRARY, QStringLiteral("ColorAndDepth")).value(QStringLiteral("nodes")).toArray();
    node = nodes.last().toObject();
    for (const QJsonValueConstRef shader : node.value(QStringLiteral("shaders")).toArray())
    {
        CHECK(technique.value(shader.toObject().value(QStringLiteral("stage")).toString()) ==
              shader.toObject().value(QStringLiteral("program")));
    }
    REQUIRE(document.Undo() == true);
    CHECK(document.GetDraft(QStringLiteral("main.lushader.json")) == originalManifest);
    CHECK(document.GetFiles() == originalFiles);
    REQUIRE(document.Redo() == true);
    CHECK(GetRayTechnique(document) == technique);
    QString error;
    const uint64 registeredRevision = document.GetRevision();
    CHECK(document.PrepareTechniques(error) == RenderGraphDocumentStatus::Ok);
    CHECK(document.GetRevision() == registeredRevision);
    QStringList saved;
    REQUIRE(document.Save(saved) == RenderGraphDocumentStatus::Ok);
    RenderGraphDocument reloaded;
    REQUIRE(reloaded.Load(package, ROOT_GRAPH) == RenderGraphDocumentStatus::Ok);
    CHECK(GetRayTechnique(reloaded) == technique);
}

TEST_CASE("pipeline technique conflicts and budgets preserve the complete draft",
          "[editor][render-graph][pipeline][technique]")
{
    QTemporaryDir project;
    RenderGraphDocument document;
    REQUIRE(document.Load(MakePackage(project), ROOT_GRAPH) == RenderGraphDocumentStatus::Ok);
    QJsonObject node = MakeCompleteRayPipeline(QStringLiteral("trace"));
    REQUIRE(document.AddNode(ROOT_GRAPH,
                             DEFAULT_CONFIGURATION,
                             MakePipelineNode(QStringLiteral("RayTracingPipeline"), QStringLiteral("trace"))) ==
            RenderGraphDocumentStatus::Ok);
    QString error;
    SECTION("independent pipelines retain their callbacks and share engine helpers")
    {
        QJsonObject manifestBudget =
            QJsonDocument::fromJson(document.GetDraft(QStringLiteral("main.lushader.json"))).object();
        QJsonObject budgets = manifestBudget.value(QStringLiteral("budgets")).toObject();
        constexpr int32 SHARED_PROGRAM_BUDGET = 16;
        budgets.insert(QStringLiteral("programs"), SHARED_PROGRAM_BUDGET);
        manifestBudget.insert(QStringLiteral("budgets"), budgets);
        REQUIRE(document.SetText(QStringLiteral("main.lushader.json"), EncodeCanonicalJson(manifestBudget)) ==
                RenderGraphDocumentStatus::Ok);
        REQUIRE(document.ApplyPipeline(ROOT_GRAPH, DEFAULT_CONFIGURATION, node) == RenderGraphDocumentStatus::Ok);
        node = MakeCompleteRayPipeline(QStringLiteral("otherTrace"));
        REQUIRE(document.AddNode(ROOT_GRAPH,
                                 DEFAULT_CONFIGURATION,
                                 MakePipelineNode(QStringLiteral("RayTracingPipeline"),
                                                  QStringLiteral("otherTrace"))) == RenderGraphDocumentStatus::Ok);
        const QStringList files = document.GetFiles();
        const QByteArray manifest = document.GetDraft(QStringLiteral("main.lushader.json"));
        const uint64 revision = document.GetRevision();
        REQUIRE(document.ApplyPipeline(ROOT_GRAPH, DEFAULT_CONFIGURATION, node, &error) ==
                RenderGraphDocumentStatus::Ok);
        CHECK(error.isEmpty() == true);
        CHECK(document.GetRevision() == revision + 1);
        CHECK(document.GetFiles().size() == files.size() + 3);
        const QJsonObject previousManifest = QJsonDocument::fromJson(manifest).object();
        const QJsonObject currentManifest =
            QJsonDocument::fromJson(document.GetDraft(QStringLiteral("main.lushader.json"))).object();
        CHECK(currentManifest.value(QStringLiteral("techniques")) ==
              previousManifest.value(QStringLiteral("techniques")));
        const QJsonArray currentPrograms = currentManifest.value(QStringLiteral("programs")).toArray();
        for (const QJsonValueConstRef program : previousManifest.value(QStringLiteral("programs")).toArray())
        {
            CHECK(currentPrograms.contains(program) == true);
        }
        CHECK(document.GetFiles().contains(QStringLiteral("scene_legacy_callbacks.slang")) == false);
        CHECK(document.GetFiles().contains(QStringLiteral("scene_payload.slang")) == false);
    }
    SECTION("a technique cannot exceed the manifest authoring budget")
    {
        QJsonObject manifest =
            QJsonDocument::fromJson(document.GetDraft(QStringLiteral("main.lushader.json"))).object();
        QJsonObject budgets = manifest.value(QStringLiteral("budgets")).toObject();
        budgets.insert(QStringLiteral("configurations"), manifest.value(QStringLiteral("techniques")).toArray().size());
        manifest.insert(QStringLiteral("budgets"), budgets);
        REQUIRE(document.SetText(QStringLiteral("main.lushader.json"), EncodeCanonicalJson(manifest)) ==
                RenderGraphDocumentStatus::Ok);
        const QStringList files = document.GetFiles();
        const uint64 revision = document.GetRevision();
        CHECK(document.ApplyPipeline(ROOT_GRAPH, DEFAULT_CONFIGURATION, node, &error) ==
              RenderGraphDocumentStatus::Capacity);
        CHECK(error.contains(QStringLiteral("budget")) == true);
        CHECK(document.GetRevision() == revision);
        CHECK(document.GetFiles() == files);
    }
}

TEST_CASE("graphics pipelines register missing techniques and retain authored recipes",
          "[editor][render-graph][pipeline][technique]")
{
    QTemporaryDir project;
    RenderGraphDocument document;
    REQUIRE(document.Load(MakePackage(project), ROOT_GRAPH) == RenderGraphDocumentStatus::Ok);
    const QString configuration = QStringLiteral("ColorAndDepth");
    const QJsonObject original =
        GetConfiguration(document, LIBRARY, configuration).value(QStringLiteral("nodes")).toArray().first().toObject();
    QJsonObject manifest = QJsonDocument::fromJson(document.GetDraft(QStringLiteral("main.lushader.json"))).object();
    QJsonObject node;
    REQUIRE(MigrateRasterNode(original, manifest, node) == true);
    QJsonArray techniques = manifest.value(QStringLiteral("techniques")).toArray();
    techniques.removeFirst();
    manifest.insert(QStringLiteral("techniques"), techniques);
    REQUIRE(document.SetText(QStringLiteral("main.lushader.json"), EncodeCanonicalJson(manifest)) ==
            RenderGraphDocumentStatus::Ok);
    REQUIRE(document.ApplyPipeline(LIBRARY, configuration, node) == RenderGraphDocumentStatus::Ok);
    manifest = QJsonDocument::fromJson(document.GetDraft(QStringLiteral("main.lushader.json"))).object();
    techniques = manifest.value(QStringLiteral("techniques")).toArray();
    REQUIRE(techniques.size() == 2);
    const QJsonObject registered = techniques.last().toObject();
    CHECK(registered.value(QStringLiteral("id")) == QStringLiteral("DefaultStaticOpaque.ColorAndDepth"));
    CHECK(registered.value(QStringLiteral("vertex")) == QStringLiteral("Geometry"));
    CHECK(registered.value(QStringLiteral("fragment")) == QStringLiteral("Color"));
    QJsonObject state = node.value(QStringLiteral("state")).toObject();
    state.insert(QStringLiteral("cull"), QStringLiteral("Back"));
    node.insert(QStringLiteral("state"), state);
    REQUIRE(document.ApplyPipeline(LIBRARY, configuration, node) == RenderGraphDocumentStatus::Ok);
    manifest = QJsonDocument::fromJson(document.GetDraft(QStringLiteral("main.lushader.json"))).object();
    const QJsonArray recipes = manifest.value(QStringLiteral("techniques"))
                                   .toArray()
                                   .last()
                                   .toObject()
                                   .value(QStringLiteral("recipes"))
                                   .toArray();
    REQUIRE(recipes.size() == 2);
    CHECK(recipes.first() == registered.value(QStringLiteral("recipes")).toArray().first());
    CHECK(recipes.last().toObject().value(QStringLiteral("cull")) == QStringLiteral("Back"));
    CHECK(recipes.first().toObject().value(QStringLiteral("id")) !=
          recipes.last().toObject().value(QStringLiteral("id")));
}

TEST_CASE("new ray shaders expose scene materials without manifest edits",
          "[editor][render-graph][pipeline][scene-materials]")
{
    QTemporaryDir project;
    const QString package = MakePackage(project);
    RenderGraphDocument document;
    REQUIRE(document.Load(package, ROOT_GRAPH) == RenderGraphDocumentStatus::Ok);
    const QJsonObject node = MakeCompleteRayPipeline(QStringLiteral("materials"));
    REQUIRE(document.AddNode(ROOT_GRAPH, DEFAULT_CONFIGURATION, node) == RenderGraphDocumentStatus::Ok);
    const QStringList originalFiles = document.GetFiles();
    REQUIRE(document.ApplyPipeline(ROOT_GRAPH, DEFAULT_CONFIGURATION, node) == RenderGraphDocumentStatus::Ok);
    const QJsonObject technique = GetRayTechnique(document);
    const QJsonObject interface = technique.value(QStringLiteral("scene_interface")).toObject();
    CHECK(interface.contains(QStringLiteral("payload")) == false);
    CHECK(document.GetFiles().contains(QStringLiteral("scene_payload.slang")) == false);
    const QByteArray manifest = document.GetDraft(QStringLiteral("main.lushader.json"));
    for (const QJsonValueConstRef value :
         QJsonDocument::fromJson(manifest).object().value(QStringLiteral("programs")).toArray())
    {
        const QJsonObject program = value.toObject();
        const QString stage = program.value(QStringLiteral("stage")).toString();
        if (technique.value(stage) != program.value(QStringLiteral("id")))
        {
            continue;
        }
        const QString source = program.value(QStringLiteral("source")).toString();
        const QByteArray text = document.GetDraft(source);
        CHECK(text.contains("SceneContext scene") == true);
        const QString description = DescribeShaderInterface(manifest, source);
        CHECK(description.contains(QStringLiteral("Scene materials enabled")) == true);
        CHECK(description.contains(QStringLiteral("Legacy ray interface")) == false);
        if (stage == QStringLiteral("closest_hit"))
        {
            CHECK(program.value(QStringLiteral("input")) == QStringLiteral("SurfaceHit"));
            CHECK(text.contains("EvaluateMaterial(scene, hit)") == true);
            CHECK(text.contains("material.BaseColor") == true);
        }
        if (stage == QStringLiteral("ray_generation"))
        {
            CHECK(program.value(QStringLiteral("output")) == QStringLiteral("Radiance"));
            CHECK(text.contains("TraceAndShade(scene = scene, queries <=> queries, ray = launch.CameraRay, "
                                "payload <=> payload)") == true);
        }
    }
    SECTION("other ray stages remain authoring drafts")
    {
        QJsonObject pipeline = GetNode(document, QStringLiteral("materials"));
        QJsonArray shaders = pipeline.value(QStringLiteral("shaders")).toArray();
        shaders.append(QJsonObject{{QStringLiteral("id"), QStringLiteral("anyHit")},
                                   {QStringLiteral("stage"), QStringLiteral("any_hit")},
                                   {QStringLiteral("program"), QStringLiteral("Program")}});
        pipeline.insert(QStringLiteral("shaders"), shaders);
        REQUIRE(document.ApplyPipeline(ROOT_GRAPH, DEFAULT_CONFIGURATION, pipeline) == RenderGraphDocumentStatus::Ok);
        const QJsonObject program = QJsonDocument::fromJson(document.GetDraft(QStringLiteral("main.lushader.json")))
                                        .object()
                                        .value(QStringLiteral("programs"))
                                        .toArray()
                                        .last()
                                        .toObject();
        CHECK(program.value(QStringLiteral("input")).toString().isEmpty() == true);
        CHECK(document.GetDraft(program.value(QStringLiteral("source")).toString()).contains("Authoring draft") ==
              true);
        REQUIRE(document.Undo() == true);
    }
    REQUIRE(document.Undo() == true);
    CHECK(document.GetFiles() == originalFiles);
    REQUIRE(document.Redo() == true);
    QStringList saved;
    REQUIRE(document.Save(saved) == RenderGraphDocumentStatus::Ok);
    RenderGraphDocument loaded;
    REQUIRE(loaded.Load(package, ROOT_GRAPH) == RenderGraphDocumentStatus::Ok);
    CHECK(GetRayTechnique(loaded) == technique);
}

TEST_CASE("legacy ray conversion preserves authored callbacks and is atomic",
          "[editor][render-graph][pipeline][scene-materials]")
{
    QTemporaryDir project;
    const QDir source(QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT "/tests/sdk_consumer/rg2/raytracing"));
    const QString package = QDir(project.path()).filePath(QStringLiteral("graphs"));
    for (const QString& file : {ROOT_GRAPH,
                                QStringLiteral("main.lushader.json.in"),
                                QStringLiteral("main_shaders/geometry.slang"),
                                QStringLiteral("main_shaders/color.slang"),
                                QStringLiteral("main_shaders/depth.slang"),
                                QStringLiteral("main_shaders/generate.slang"),
                                QStringLiteral("main_shaders/miss.slang"),
                                QStringLiteral("main_shaders/closest.slang")})
    {
        QFile input(source.filePath(file));
        REQUIRE(input.open(QIODevice::ReadOnly) == true);
        QByteArray bytes = input.readAll();
        bytes.replace("@RG2_TEST_PROFILES@", "[\"metal\", \"wgsl\"]");
        REQUIRE(QDir().mkpath(QFileInfo(QDir(package).filePath(file)).absolutePath()) == true);
        QFile output(QDir(package).filePath(file.endsWith(QStringLiteral(".in")) ? file.chopped(3) : file));
        REQUIRE(output.open(QIODevice::WriteOnly) == true);
        REQUIRE(output.write(bytes) == bytes.size());
    }
    RenderGraphDocument document;
    REQUIRE(document.Load(package, ROOT_GRAPH) == RenderGraphDocumentStatus::Ok);
    const QString manifestFile = QStringLiteral("main.lushader.json");
    const QByteArray originalManifest = document.GetDraft(manifestFile);
    const QByteArray originalGraph = document.GetDraft(ROOT_GRAPH);
    const QStringList originalFiles = document.GetFiles();
    QMap<QString, QByteArray> originalSources;
    for (const QString& file : originalFiles)
    {
        if (file.endsWith(QStringLiteral(".slang")) == true)
        {
            originalSources.insert(file, document.GetDraft(file));
        }
    }
    CHECK(DescribeShaderInterface(originalManifest, QStringLiteral("main_shaders/closest.slang"))
              .contains(QStringLiteral("material tint: return input.Color.xyz")) == true);
    QString error;
    const uint64 revision = document.GetRevision();
    SECTION("connecting Scene enables the complete bundle in one undo step")
    {
        REQUIRE(document.Disconnect(ROOT_GRAPH,
                                    DEFAULT_CONFIGURATION,
                                    QStringLiteral("scene.scene"),
                                    QStringLiteral("trace.scene")) == RenderGraphDocumentStatus::Ok);
        const uint64 disconnected = document.GetRevision();
        REQUIRE(document.Connect(ROOT_GRAPH,
                                 DEFAULT_CONFIGURATION,
                                 QStringLiteral("scene.scene"),
                                 QStringLiteral("trace.scene")) == RenderGraphDocumentStatus::Ok);
        CHECK(document.GetRevision() == disconnected + 1);
        CHECK(GetRayTechnique(document).contains(QStringLiteral("scene_interface")) == true);
        CHECK(QJsonDocument::fromJson(document.GetDraft(ROOT_GRAPH))
                  .object()
                  .value(QStringLiteral("configurations"))
                  .toArray()
                  .at(0)
                  .toObject()
                  .value(QStringLiteral("edges"))
                  .toArray()
                  .contains(QJsonObject{{QStringLiteral("from"), QStringLiteral("scene.scene")},
                                        {QStringLiteral("to"), QStringLiteral("trace.scene")}}) == true);
        REQUIRE(document.Undo() == true);
        CHECK(document.GetDraft(manifestFile) == originalManifest);
        CHECK(document.GetDraft(ROOT_GRAPH) != originalGraph);
        REQUIRE(document.Redo() == true);
        CHECK(QJsonDocument::fromJson(document.GetDraft(ROOT_GRAPH))
                  .object()
                  .value(QStringLiteral("configurations"))
                  .toArray()
                  .at(0)
                  .toObject()
                  .value(QStringLiteral("edges"))
                  .toArray()
                  .contains(QJsonObject{{QStringLiteral("from"), QStringLiteral("scene.scene")},
                                        {QStringLiteral("to"), QStringLiteral("trace.scene")}}) == true);
    }
    SECTION("expansion preserves all groups and save reload keeps partial selection")
    {
        REQUIRE(document.ExpandSceneBundle(ROOT_GRAPH, DEFAULT_CONFIGURATION, QStringLiteral("trace")) ==
                RenderGraphDocumentStatus::Ok);
        CHECK(document.GetRevision() == revision + 1);
        const QJsonArray edges =
            GetConfiguration(document, ROOT_GRAPH, DEFAULT_CONFIGURATION).value(QStringLiteral("edges")).toArray();
        CHECK(edges.size() == 7);
        QJsonObject trace;
        for (const QJsonValueConstRef value :
             GetConfiguration(document, ROOT_GRAPH, DEFAULT_CONFIGURATION).value(QStringLiteral("nodes")).toArray())
        {
            if (value.toObject().value(QStringLiteral("id")).toString() == QStringLiteral("trace"))
            {
                trace = value.toObject();
            }
        }
        REQUIRE(document.ApplyPipeline(ROOT_GRAPH, DEFAULT_CONFIGURATION, trace, &error) ==
                RenderGraphDocumentStatus::Ok);

        CHECK(GetRayTechnique(document).contains(QStringLiteral("scene_interface")) == true);
        CHECK(CheckRenderGraphLink(document,
                                   ROOT_GRAPH,
                                   DEFAULT_CONFIGURATION,
                                   QStringLiteral("scene.scene"),
                                   QStringLiteral("trace.scene"))
                  .Code == QStringLiteral("MultipleWriters"));
        REQUIRE(document.Disconnect(ROOT_GRAPH,
                                    DEFAULT_CONFIGURATION,
                                    QStringLiteral("scene.materials"),
                                    QStringLiteral("trace.scene_materials")) == RenderGraphDocumentStatus::Ok);
        REQUIRE(document.Disconnect(ROOT_GRAPH,
                                    DEFAULT_CONFIGURATION,
                                    QStringLiteral("scene.lights"),
                                    QStringLiteral("trace.scene_lights")) == RenderGraphDocumentStatus::Ok);
        QStringList saved;
        REQUIRE(document.Save(saved) == RenderGraphDocumentStatus::Ok);
        RenderGraphDocument loaded;
        REQUIRE(loaded.Load(package, ROOT_GRAPH) == RenderGraphDocumentStatus::Ok);
        CHECK(loaded.GetDraft(ROOT_GRAPH) == document.GetDraft(ROOT_GRAPH));
        CHECK(loaded.GetDraft(ROOT_GRAPH).contains("trace.scene_geometry") == true);
        CHECK(loaded.GetDraft(ROOT_GRAPH).contains("trace.scene_materials") == false);
    }
    SECTION("conversion")
    {
        const QJsonObject manifestBefore = QJsonDocument::fromJson(originalManifest).object();
        REQUIRE(document.EnableSceneMaterials(error) == RenderGraphDocumentStatus::Ok);
        CHECK(error.isEmpty() == true);
        CHECK(document.GetRevision() == revision + 1);
        const QJsonObject technique = GetRayTechnique(document);
        CHECK(technique.contains(QStringLiteral("scene_interface")) == true);
        CHECK(technique.value(QStringLiteral("recipes")).toArray().size() == 1);
        for (QMap<QString, QByteArray>::const_iterator file = originalSources.constBegin();
             file != originalSources.constEnd();
             ++file)
        {
            CHECK(document.GetDraft(file.key()) == file.value());
        }
        const QByteArray converted = document.GetDraft(manifestFile);
        const QJsonObject manifestAfter = QJsonDocument::fromJson(converted).object();
        CHECK(manifestAfter.value(QStringLiteral("budgets")) == manifestBefore.value(QStringLiteral("budgets")));
        CHECK(manifestAfter.value(QStringLiteral("programs")).toArray().size() ==
              manifestBefore.value(QStringLiteral("programs")).toArray().size());
        CHECK(document.GetDraft(ROOT_GRAPH) == originalGraph);
        CHECK(manifestAfter.value(QStringLiteral("programs")) == manifestBefore.value(QStringLiteral("programs")));
        CHECK(document.GetFiles() == originalFiles);
        CHECK(technique.value(QStringLiteral("scene_interface")).toObject().contains(QStringLiteral("payload")) ==
              false);
        REQUIRE(document.EnableSceneMaterials(error) == RenderGraphDocumentStatus::Ok);
        CHECK(document.GetRevision() == revision + 1);
        REQUIRE(document.Undo() == true);
        CHECK(document.GetDraft(manifestFile) == originalManifest);
        CHECK(document.GetDraft(ROOT_GRAPH) == originalGraph);
        CHECK(document.GetFiles() == originalFiles);
        REQUIRE(document.Redo() == true);
        CHECK(document.GetDraft(manifestFile) == converted);
        QStringList saved;
        REQUIRE(document.Save(saved) == RenderGraphDocumentStatus::Ok);
        RenderGraphDocument loaded;
        REQUIRE(loaded.Load(package, ROOT_GRAPH) == RenderGraphDocumentStatus::Ok);
        CHECK(loaded.GetDraft(manifestFile) == converted);
    }
    SECTION("legacy technique repair preserves callback bytes")
    {
        const QJsonObject technique = GetRayTechnique(document);
        QJsonObject manifest = QJsonDocument::fromJson(originalManifest).object();
        QJsonArray techniques = manifest.value(QStringLiteral("techniques")).toArray();
        techniques.removeLast();
        manifest.insert(QStringLiteral("techniques"), techniques);
        REQUIRE(document.SetText(manifestFile, EncodeCanonicalJson(manifest)) == RenderGraphDocumentStatus::Ok);
        const uint64 beforeRepair = document.GetRevision();
        REQUIRE(document.PrepareTechniques(error) == RenderGraphDocumentStatus::Ok);
        CHECK(document.GetRevision() == beforeRepair + 1);
        const QJsonObject repaired = GetRayTechnique(document);
        CHECK(repaired.value(QStringLiteral("ray_generation")) == technique.value(QStringLiteral("ray_generation")));
        CHECK(repaired.value(QStringLiteral("miss")) == technique.value(QStringLiteral("miss")));
        CHECK(repaired.value(QStringLiteral("closest_hit")) == technique.value(QStringLiteral("closest_hit")));
        CHECK(repaired.contains(QStringLiteral("scene_interface")) == false);
        CHECK(document.GetDraft(ROOT_GRAPH) == originalGraph);
        for (QMap<QString, QByteArray>::const_iterator file = originalSources.constBegin();
             file != originalSources.constEnd();
             ++file)
        {
            CHECK(document.GetDraft(file.key()) == file.value());
        }
        REQUIRE(document.Undo() == true);
        CHECK(GetRayTechnique(document).isEmpty() == true);
    }
    SECTION("malformed callback preserves every file")
    {
        QJsonObject manifest = QJsonDocument::fromJson(originalManifest).object();
        QJsonArray programs = manifest.value(QStringLiteral("programs")).toArray();
        for (qsizetype index = 0; index < programs.size(); ++index)
        {
            QJsonObject program = programs.at(index).toObject();
            if (program.value(QStringLiteral("stage")).toString() == QStringLiteral("closest_hit"))
            {
                program.insert(QStringLiteral("input"), QStringLiteral("Ray"));
                programs.replace(index, program);
            }
        }
        manifest.insert(QStringLiteral("programs"), programs);
        const QByteArray invalidManifest = EncodeCanonicalJson(manifest);
        REQUIRE(document.SetText(manifestFile, invalidManifest) == RenderGraphDocumentStatus::Ok);
        const uint64 invalidRevision = document.GetRevision();
        REQUIRE(document.EnableSceneMaterials(error) == RenderGraphDocumentStatus::InvalidEdit);
        CHECK(error.isEmpty() == false);
        CHECK(document.GetRevision() == invalidRevision);
        CHECK(document.GetDraft(manifestFile) == invalidManifest);
        CHECK(document.GetDraft(ROOT_GRAPH) == originalGraph);
        CHECK(document.GetFiles() == originalFiles);
    }
    SECTION("conversion reuses full program and artifact budgets")
    {
        QJsonObject manifest = QJsonDocument::fromJson(originalManifest).object();
        const QJsonArray programs = manifest.value(QStringLiteral("programs")).toArray();
        QJsonObject budgets = manifest.value(QStringLiteral("budgets")).toObject();
        budgets.insert(QStringLiteral("programs"), programs.size());
        budgets.insert(QStringLiteral("artifacts"),
                       programs.size() * manifest.value(QStringLiteral("profiles")).toArray().size());
        manifest.insert(QStringLiteral("budgets"), budgets);
        const QByteArray fullManifest = EncodeCanonicalJson(manifest);
        REQUIRE(document.SetText(manifestFile, fullManifest) == RenderGraphDocumentStatus::Ok);
        const uint64 conversionRevision = document.GetRevision();
        REQUIRE(document.EnableSceneMaterials(error) == RenderGraphDocumentStatus::Ok);
        CHECK(error.isEmpty() == true);
        CHECK(document.GetRevision() == conversionRevision + 1);
        const QJsonObject converted = QJsonDocument::fromJson(document.GetDraft(manifestFile)).object();
        CHECK(converted.value(QStringLiteral("budgets")).toObject() == budgets);
        const QJsonArray convertedPrograms = converted.value(QStringLiteral("programs")).toArray();
        REQUIRE(convertedPrograms.size() == programs.size());
        for (qsizetype index = 0; index < programs.size(); ++index)
        {
            CHECK(convertedPrograms.at(index).toObject().value(QStringLiteral("id")) ==
                  programs.at(index).toObject().value(QStringLiteral("id")));
        }
        CHECK(document.GetDraft(ROOT_GRAPH) == originalGraph);
        for (QMap<QString, QByteArray>::const_iterator file = originalSources.constBegin();
             file != originalSources.constEnd();
             ++file)
        {
            CHECK(document.GetDraft(file.key()) == file.value());
        }
        REQUIRE(document.Undo() == true);
        CHECK(document.GetDraft(manifestFile) == fullManifest);
        CHECK(document.GetFiles() == originalFiles);
        REQUIRE(document.Redo() == true);
        CHECK(QJsonDocument::fromJson(document.GetDraft(manifestFile)).object() == converted);
        QStringList saved;
        REQUIRE(document.Save(saved) == RenderGraphDocumentStatus::Ok);
        RenderGraphDocument loaded;
        REQUIRE(loaded.Load(package, ROOT_GRAPH) == RenderGraphDocumentStatus::Ok);
        CHECK(QJsonDocument::fromJson(loaded.GetDraft(manifestFile)).object() == converted);
    }
}

TEST_CASE("independent graphics shaders coexist with a legacy raster in one package",
          "[editor][render-graph][pipeline][technique]")
{
    QTemporaryDir project;
    const QString package = MakePackage(project);
    RenderGraphDocument document;
    REQUIRE(document.Load(package, ROOT_GRAPH) == RenderGraphDocumentStatus::Ok);
    const QString configuration = QStringLiteral("ColorAndDepth");
    QJsonObject manifest = QJsonDocument::fromJson(document.GetDraft(QStringLiteral("main.lushader.json"))).object();
    const QJsonArray originalTechniques = manifest.value(QStringLiteral("techniques")).toArray();
    QJsonArray programs = manifest.value(QStringLiteral("programs")).toArray();
    QJsonObject fragment = programs.at(1).toObject();
    fragment.insert(QStringLiteral("id"), QStringLiteral("GBuffer"));
    fragment.insert(QStringLiteral("function"), QStringLiteral("GBufferMain"));
    programs.append(fragment);
    manifest.insert(QStringLiteral("programs"), programs);
    QJsonObject budgets = manifest.value(QStringLiteral("budgets")).toObject();
    constexpr int32 PROGRAM_BUDGET = 4;
    budgets.insert(QStringLiteral("programs"), PROGRAM_BUDGET);
    manifest.insert(QStringLiteral("budgets"), budgets);
    REQUIRE(document.SetText(QStringLiteral("main.lushader.json"), EncodeCanonicalJson(manifest)) ==
            RenderGraphDocumentStatus::Ok);
    const QJsonObject original =
        GetConfiguration(document, LIBRARY, configuration).value(QStringLiteral("nodes")).toArray().first().toObject();
    QJsonObject node;
    REQUIRE(MigrateRasterNode(original, manifest, node) == true);
    node.insert(QStringLiteral("id"), QStringLiteral("gbuffer"));
    QJsonArray shaders = node.value(QStringLiteral("shaders")).toArray();
    QJsonObject shader = shaders.at(1).toObject();
    shader.insert(QStringLiteral("program"), QStringLiteral("GBuffer"));
    shaders.replace(1, shader);
    node.insert(QStringLiteral("shaders"), shaders);
    REQUIRE(document.AddNode(LIBRARY,
                             configuration,
                             MakePipelineNode(QStringLiteral("GraphicsPipeline"), QStringLiteral("gbuffer"))) ==
            RenderGraphDocumentStatus::Ok);
    bool hasIdentityCollision = false;
    SECTION("legacy raster") {}
    SECTION("converted graphics pipeline")
    {
        QJsonObject converted;
        REQUIRE(MigrateRasterNode(original, manifest, converted) == true);
        REQUIRE(document.ApplyPipeline(LIBRARY, configuration, converted) == RenderGraphDocumentStatus::Ok);
    }
    SECTION("stable technique ID already belongs to a renamed pair")
    {
        QJsonArray existing = manifest.value(QStringLiteral("techniques")).toArray();
        QJsonObject renamed = existing.first().toObject();
        renamed.insert(QStringLiteral("id"), QStringLiteral("DefaultStaticOpaque.ColorAndDepth.Geometry.GBuffer"));
        existing.append(renamed);
        manifest.insert(QStringLiteral("techniques"), existing);
        REQUIRE(document.SetText(QStringLiteral("main.lushader.json"), EncodeCanonicalJson(manifest)) ==
                RenderGraphDocumentStatus::Ok);
        hasIdentityCollision = true;
    }
    const QJsonValue expectedDraw =
        GetConfiguration(document, LIBRARY, configuration).value(QStringLiteral("nodes")).toArray().first();
    const QByteArray before = document.GetDraft(QStringLiteral("main.lushader.json"));
    QString error;
    REQUIRE(document.ApplyPipeline(LIBRARY, configuration, node, &error) == RenderGraphDocumentStatus::Ok);
    manifest = QJsonDocument::fromJson(document.GetDraft(QStringLiteral("main.lushader.json"))).object();
    const QJsonArray techniques = manifest.value(QStringLiteral("techniques")).toArray();
    REQUIRE(techniques.size() == originalTechniques.size() + (hasIdentityCollision == true ? 2 : 1));
    CHECK(techniques.first() == originalTechniques.first());
    CHECK(techniques.last().toObject().value(QStringLiteral("id")) ==
          (hasIdentityCollision == true ? QStringLiteral("DefaultStaticOpaque.ColorAndDepth.Geometry.GBuffer_2")
                                        : QStringLiteral("DefaultStaticOpaque.ColorAndDepth.Geometry.GBuffer")));
    CHECK(techniques.last().toObject().value(QStringLiteral("fragment")) == QStringLiteral("GBuffer"));
    CHECK(GetConfiguration(document, LIBRARY, configuration).value(QStringLiteral("nodes")).toArray().first() ==
          expectedDraw);
    REQUIRE(document.Undo() == true);
    CHECK(document.GetDraft(QStringLiteral("main.lushader.json")) == before);
    REQUIRE(document.Redo() == true);
    QStringList saved;
    REQUIRE(document.Save(saved) == RenderGraphDocumentStatus::Ok);
    RenderGraphDocument reloaded;
    REQUIRE(reloaded.Load(package, ROOT_GRAPH) == RenderGraphDocumentStatus::Ok);
    CHECK(reloaded.GetDraft(QStringLiteral("main.lushader.json")) ==
          document.GetDraft(QStringLiteral("main.lushader.json")));
}

namespace
{
QJsonObject GetProgram(const RenderGraphDocument& document, const QString& identity)
{
    const QJsonObject manifest =
        QJsonDocument::fromJson(document.GetDraft(QStringLiteral("main.lushader.json"))).object();
    for (const QJsonValueConstRef value : manifest.value(QStringLiteral("programs")).toArray())
    {
        if (value.toObject().value(QStringLiteral("id")).toString() == identity)
        {
            return value.toObject();
        }
    }
    return {};
}

QJsonObject AddComputeShader(QJsonObject node)
{
    node.insert(QStringLiteral("shaders"),
                QJsonArray{QJsonObject{{QStringLiteral("id"), QStringLiteral("kernel")},
                                       {QStringLiteral("stage"), QStringLiteral("compute")},
                                       {QStringLiteral("program"), QStringLiteral("Program")}}});
    return node;
}
} // namespace

TEST_CASE("scene compute nodes use automatic state and launch size while generic compute stays unchanged",
          "[editor][render-graph][pipeline][scene-compute]")
{
    const QJsonObject generic = MakePipelineNode(QStringLiteral("ComputePipeline"), QStringLiteral("work"));
    CHECK(generic.value(QStringLiteral("state")).toObject() ==
          QJsonObject{{QStringLiteral("group_size"), QJsonArray{1, 1, 1}}});
    CHECK(generic.value(QStringLiteral("invocation")).toObject() ==
          QJsonObject{{QStringLiteral("dimensions"), QJsonArray{1, 1, 1}}});
    CHECK(IsSceneComputeNode(generic) == false);
    CHECK(UsesRayLaunch(generic) == false);
    CHECK(ApplyComputeProfile(generic, generic) == generic);
    {
        RenderGraphPipelineEditor editor(generic);
        CHECK(editor.findChild<QComboBox*>(QStringLiteral("rayLaunchSizeMode")) == nullptr);
        CHECK(editor.findChild<QGroupBox*>(QStringLiteral("renderGraphComputeAdvanced")) == nullptr);
    }

    QJsonObject scene;
    REQUIRE(MakeSceneComputeNode(generic, scene) == true);
    CHECK(IsSceneComputeNode(scene) == true);
    CHECK(UsesRayLaunch(scene) == true);
    const QJsonArray inputs = scene.value(QStringLiteral("inputs")).toArray();
    REQUIRE(inputs.size() == 2);
    CHECK(inputs.at(0).toObject() == QJsonObject{{QStringLiteral("id"), QStringLiteral("scene")},
                                                 {QStringLiteral("type"), QStringLiteral("Scene")},
                                                 {QStringLiteral("required"), true}});
    CHECK(inputs.at(1).toObject().value(QStringLiteral("type")) == QStringLiteral("View"));
    CHECK(scene.value(QStringLiteral("state")).toObject().isEmpty() == true);
    CHECK(scene.value(QStringLiteral("invocation")).toObject().value(QStringLiteral("dimensions")) ==
          QStringLiteral("ColorTarget"));
    QJsonObject preserved{{QStringLiteral("id"), QStringLiteral("unchanged")}};
    CHECK(MakeSceneComputeNode(scene, preserved) == false);
    CHECK(MakeSceneComputeNode(MakePipelineNode(QStringLiteral("RayTracingPipeline"), QStringLiteral("ray")),
                               preserved) == false);
    CHECK(preserved == QJsonObject{{QStringLiteral("id"), QStringLiteral("unchanged")}});
    // Removing the Scene input restores the generic draft's explicit fields.
    QJsonObject withoutScene = scene;
    withoutScene.insert(QStringLiteral("inputs"), QJsonArray{inputs.at(1)});
    const QJsonObject restored = ApplyComputeProfile(scene, withoutScene);
    CHECK(restored.value(QStringLiteral("state")) == generic.value(QStringLiteral("state")));
    CHECK(restored.value(QStringLiteral("invocation")) == generic.value(QStringLiteral("invocation")));

    RenderGraphPipelineEditor editor(scene);
    QJsonObject applied;
    QObject::connect(&editor, &RenderGraphPipelineEditor::Edited, &editor, [&applied](const QJsonObject& candidate) {
        applied = candidate;
    });
    QComboBox* mode = editor.findChild<QComboBox*>(QStringLiteral("rayLaunchSizeMode"));
    QSpinBox* width = editor.findChild<QSpinBox*>(QStringLiteral("rayLaunchDimension0"));
    QGroupBox* advanced = editor.findChild<QGroupBox*>(QStringLiteral("renderGraphComputeAdvanced"));
    QComboBox* groupSize = editor.findChild<QComboBox*>(QStringLiteral("renderGraphComputeGroupSize"));
    QLabel* warning = editor.findChild<QLabel*>(QStringLiteral("renderGraphComputeGroupSizeWarning"));
    QPushButton* automatic = editor.findChild<QPushButton*>(QStringLiteral("renderGraphComputeAutomatic"));
    REQUIRE(mode != nullptr);
    REQUIRE(width != nullptr);
    REQUIRE(advanced != nullptr);
    REQUIRE(groupSize != nullptr);
    REQUIRE(warning != nullptr);
    REQUIRE(automatic != nullptr);
    CHECK(mode->currentText() == QStringLiteral("Match color target"));
    CHECK(advanced->isChecked() == false);
    CHECK(groupSize->currentText() == QStringLiteral("64 × 1 × 1"));
    CHECK(warning->isHidden() == true);
    CHECK(applied.isEmpty() == true);
    mode->setCurrentIndex(1);
    width->setValue(97);
    CHECK(applied.value(QStringLiteral("invocation")).toObject().value(QStringLiteral("dimensions")).toArray() ==
          QJsonArray{97, 1, 1});
    mode->setCurrentIndex(0);
    CHECK(applied.value(QStringLiteral("invocation")).toObject().value(QStringLiteral("dimensions")) ==
          QStringLiteral("ColorTarget"));
    advanced->setChecked(true);
    CHECK(applied.value(QStringLiteral("state")).toObject() ==
          QJsonObject{{QStringLiteral("group_size"), GetSceneComputeGroupSize()}});
    CHECK(GetSceneComputeGroupSize() == QJsonArray{64, 1, 1});
    groupSize->setCurrentIndex(1);
    CHECK(applied.value(QStringLiteral("state")).toObject().value(QStringLiteral("group_size")).toArray() ==
          QJsonArray{8, 8, 1});
    advanced->setChecked(false);
    CHECK(applied.value(QStringLiteral("state")).toObject().isEmpty() == true);

    // The canvas field form uses the same operation while the Properties inspector is absent.
    RenderGraphPipelineEditor canvasEditor(scene);
    canvasEditor.ShowParts();
    QJsonObject canvasEdit;
    QObject::connect(&canvasEditor,
                     &RenderGraphPipelineEditor::Edited,
                     &canvasEditor,
                     [&canvasEdit](const QJsonObject& candidate) { canvasEdit = candidate; });
    QGroupBox* canvasAdvanced = canvasEditor.findChild<QGroupBox*>(QStringLiteral("renderGraphComputeAdvanced"));
    QComboBox* canvasGroup = canvasEditor.findChild<QComboBox*>(QStringLiteral("renderGraphComputeGroupSize"));
    QComboBox* launchModeOrNull = canvasEditor.findChild<QComboBox*>(QStringLiteral("rayLaunchSizeMode"));
    QSpinBox* workItemsOrNull = canvasEditor.findChild<QSpinBox*>(QStringLiteral("sceneWorkItemCount"));
    REQUIRE(canvasAdvanced != nullptr);
    REQUIRE(canvasGroup != nullptr);
    REQUIRE(launchModeOrNull != nullptr);
    REQUIRE(workItemsOrNull != nullptr);
    launchModeOrNull->setCurrentText(QStringLiteral("Work items"));
    workItemsOrNull->setValue(7001);
    QJsonObject invocation = canvasEdit.value(QStringLiteral("invocation")).toObject();
    CHECK(invocation.value(QStringLiteral("work_items")).toInt() == 7001);
    CHECK(invocation.contains(QStringLiteral("dimensions")) == false);
    launchModeOrNull->setCurrentText(QStringLiteral("Match color target"));
    invocation = canvasEdit.value(QStringLiteral("invocation")).toObject();
    CHECK(invocation.value(QStringLiteral("dimensions")).toString() == QStringLiteral("ColorTarget"));
    CHECK(invocation.contains(QStringLiteral("work_items")) == false);
    canvasAdvanced->setChecked(true);
    canvasGroup->setCurrentIndex(1);
    CHECK(canvasEdit.value(QStringLiteral("state")).toObject().value(QStringLiteral("group_size")).toArray() ==
          QJsonArray{8, 8, 1});

    // A saved draft with an unsupported group size opens unchanged and offers the repair.
    QJsonObject unsupported = scene;
    unsupported.insert(QStringLiteral("state"), QJsonObject{{QStringLiteral("group_size"), QJsonArray{32, 2, 1}}});
    RenderGraphPipelineEditor unsupportedEditor(unsupported);
    QJsonObject repaired;
    QObject::connect(&unsupportedEditor,
                     &RenderGraphPipelineEditor::Edited,
                     &unsupportedEditor,
                     [&repaired](const QJsonObject& candidate) { repaired = candidate; });
    QLabel* unsupportedWarning =
        unsupportedEditor.findChild<QLabel*>(QStringLiteral("renderGraphComputeGroupSizeWarning"));
    REQUIRE(unsupportedWarning != nullptr);
    CHECK(unsupportedWarning->isHidden() == false);
    CHECK(unsupportedWarning->text().contains(QStringLiteral("32,2,1")) == true);
    CHECK(repaired.isEmpty() == true);
    unsupportedEditor.findChild<QPushButton*>(QStringLiteral("renderGraphComputeAutomatic"))->click();
    CHECK(repaired.value(QStringLiteral("state")).toObject().isEmpty() == true);
    CHECK(unsupportedWarning->isHidden() == true);
}

TEST_CASE("adding a Scene read input makes a compute node a scene compute pass",
          "[editor][render-graph][pipeline][scene-compute]")
{
    RenderGraphPipelineEditor editor(MakePipelineNode(QStringLiteral("ComputePipeline"), QStringLiteral("work")));
    QJsonObject applied;
    QObject::connect(&editor, &RenderGraphPipelineEditor::Edited, &editor, [&applied](const QJsonObject& candidate) {
        applied = candidate;
    });
    QTableWidget* inputs = editor.findChild<QTableWidget*>(QStringLiteral("inputs"));
    REQUIRE(inputs != nullptr);
    editor.findChild<QPushButton*>(QStringLiteral("renderGraphAdd_inputs"))->click();
    CHECK(IsSceneComputeNode(applied) == false);
    CHECK(applied.value(QStringLiteral("state")).toObject().contains(QStringLiteral("group_size")) == true);
    QComboBox* type = qobject_cast<QComboBox*>(inputs->cellWidget(0, 1));
    REQUIRE(type != nullptr);
    type->setCurrentText(QStringLiteral("Scene"));
    CHECK(IsSceneComputeNode(applied) == true);
    CHECK(applied.value(QStringLiteral("state")).toObject().isEmpty() == true);
    CHECK(applied.value(QStringLiteral("invocation")).toObject().value(QStringLiteral("dimensions")) ==
          QStringLiteral("ColorTarget"));
    type->setCurrentText(QStringLiteral("ColorTexture"));
    CHECK(IsSceneComputeNode(applied) == false);
    CHECK(applied.value(QStringLiteral("state")).toObject() ==
          QJsonObject{{QStringLiteral("group_size"), QJsonArray{1, 1, 1}}});
    CHECK(applied.value(QStringLiteral("invocation")).toObject().value(QStringLiteral("dimensions")).toArray() ==
          QJsonArray{1, 1, 1});
}

TEST_CASE("generic compute drafts round-trip unchanged through editing and save",
          "[editor][render-graph][pipeline][scene-compute]")
{
    QTemporaryDir project;
    const QString package = MakePackage(project);
    RenderGraphDocument document;
    REQUIRE(document.Load(package, ROOT_GRAPH) == RenderGraphDocumentStatus::Ok);
    QJsonObject legacy = AddComputeShader(MakePipelineNode(QStringLiteral("ComputePipeline"), QStringLiteral("work")));
    legacy.insert(QStringLiteral("state"), QJsonObject{{QStringLiteral("group_size"), QJsonArray{8, 8, 1}}});
    legacy.insert(QStringLiteral("invocation"), QJsonObject{{QStringLiteral("dimensions"), QJsonArray{12, 8, 1}}});
    REQUIRE(document.AddNode(ROOT_GRAPH, DEFAULT_CONFIGURATION, legacy) == RenderGraphDocumentStatus::Ok);
    REQUIRE(document.ApplyPipeline(ROOT_GRAPH, DEFAULT_CONFIGURATION, legacy) == RenderGraphDocumentStatus::Ok);
    const QJsonObject saved = GetNode(document, QStringLiteral("work"));
    const QString programName =
        saved.value(QStringLiteral("shaders")).toArray().at(0).toObject().value(QStringLiteral("program")).toString();
    const QJsonObject program = GetProgram(document, programName);
    CHECK(program.value(QStringLiteral("output")).toString().isEmpty() == true);
    const QByteArray source = document.GetDraft(program.value(QStringLiteral("source")).toString());
    CHECK(source.contains("[stage(compute), threads(1, 1, 1)]") == true);
    CHECK(source.contains("SceneContext") == false);
    CHECK(GetRayTechnique(document).isEmpty() == true);
    QStringList files;
    REQUIRE(document.Save(files) == RenderGraphDocumentStatus::Ok);

    RenderGraphDocument reloaded;
    REQUIRE(reloaded.Load(package, ROOT_GRAPH) == RenderGraphDocumentStatus::Ok);
    const QByteArray original = reloaded.GetDraft(ROOT_GRAPH);
    const QByteArray originalManifest = reloaded.GetDraft(QStringLiteral("main.lushader.json"));
    RenderGraphPipelineEditor editor(GetNode(reloaded, QStringLiteral("work")));
    QJsonObject applied;
    QObject::connect(&editor,
                     &RenderGraphPipelineEditor::Edited,
                     &editor,
                     [&reloaded, &applied](const QJsonObject& candidate) {
                         applied = candidate;
                         REQUIRE(reloaded.ReplaceNode(ROOT_GRAPH, DEFAULT_CONFIGURATION, candidate) ==
                                 RenderGraphDocumentStatus::Ok);
                     });
    CHECK(applied.isEmpty() == true);
    CHECK(editor.findChild<QComboBox*>(QStringLiteral("rayLaunchSizeMode")) == nullptr);
    QWidget* groupSizeOrNull = nullptr;
    for (QWidget* widget : editor.findChildren<QWidget*>())
    {
        if (widget->property("renderGraphField").toString() == QStringLiteral("state.group_size"))
        {
            groupSizeOrNull = widget;
        }
    }
    REQUIRE(groupSizeOrNull != nullptr);
    QSpinBox* groupWidth = groupSizeOrNull->findChild<QSpinBox*>();
    REQUIRE(groupWidth != nullptr);
    CHECK(groupWidth->value() == 8);
    groupWidth->setValue(4);
    CHECK(GetNode(reloaded, QStringLiteral("work")).value(QStringLiteral("state")).toObject() ==
          QJsonObject{{QStringLiteral("group_size"), QJsonArray{4, 8, 1}}});
    groupWidth->setValue(8);
    CHECK(reloaded.GetDraft(ROOT_GRAPH) == original);
    CHECK(reloaded.GetDraft(QStringLiteral("main.lushader.json")) == originalManifest);
}

TEST_CASE("scene compute shaders use the scene-aware stub, technique and interface panel",
          "[editor][render-graph][pipeline][scene-compute]")
{
    QTemporaryDir project;
    const QString package = MakePackage(project);
    RenderGraphDocument document;
    REQUIRE(document.Load(package, ROOT_GRAPH) == RenderGraphDocumentStatus::Ok);
    const QStringList originalFiles = document.GetFiles();
    QJsonObject node;
    REQUIRE(MakeSceneComputeNode(MakePipelineNode(QStringLiteral("ComputePipeline"), QStringLiteral("trace")), node) ==
            true);
    node = AddComputeShader(node);
    REQUIRE(document.AddNode(ROOT_GRAPH, DEFAULT_CONFIGURATION, node) == RenderGraphDocumentStatus::Ok);
    REQUIRE(document.ApplyPipeline(ROOT_GRAPH, DEFAULT_CONFIGURATION, node) == RenderGraphDocumentStatus::Ok);
    const QJsonObject technique = GetRayTechnique(document);
    CHECK(technique.value(QStringLiteral("configuration")) == QStringLiteral("RayTracing"));
    CHECK(technique.value(QStringLiteral("recipes")).toArray() ==
          QJsonArray{QJsonObject{{QStringLiteral("id"), QStringLiteral("Triangles")}}});
    CHECK(technique.value(QStringLiteral("scene_interface")).toObject().value(QStringLiteral("version")) == 1);
    CHECK(technique.contains(QStringLiteral("ray_generation")) == false);
    RenderGraphSceneQueryBudgets budgets;
    CHECK(document.GetSceneQueryBudgets(budgets) == true);
    const QString programName = GetNode(document, QStringLiteral("trace"))
                                    .value(QStringLiteral("shaders"))
                                    .toArray()
                                    .at(0)
                                    .toObject()
                                    .value(QStringLiteral("program"))
                                    .toString();
    const QJsonObject program = GetProgram(document, programName);
    CHECK(program.value(QStringLiteral("stage")) == QStringLiteral("compute"));
    CHECK(program.value(QStringLiteral("input")) == QStringLiteral("RayLaunch"));
    CHECK(program.value(QStringLiteral("output")) == QStringLiteral("Radiance"));
    CHECK(program.value(QStringLiteral("bindings")).toArray().isEmpty() == true);
    const QString sourceFile = program.value(QStringLiteral("source")).toString();
    const QByteArray source = document.GetDraft(sourceFile);
    CHECK(source.contains("float32x3 ShaderMain(SceneContext scene, RayLaunch launch, inout RayQueryContext queries, "
                          "in ShaderMainResources resources)") == true);
    CHECK(source.contains("#include \"graph_resources.luslh\"") == true);
    CHECK(program.contains(QStringLiteral("graph_resources")) == false);
    CHECK(source.contains("TraceClosest(scene = scene, queries <=> queries, ray = launch.CameraRay, outHit => hit)") ==
          true);
    CHECK(source.contains("TraceAndShade(") == false);
    const QByteArray manifest = document.GetDraft(QStringLiteral("main.lushader.json"));
    const QString description = DescribeShaderInterface(manifest, sourceFile, {{sourceFile, source}});
    CHECK(description.contains(QStringLiteral("Scene compute pass")) == true);
    CHECK(description.contains(
              QStringLiteral("float32x3 ShaderMain(\n    in SceneContext scene,\n    in RayLaunch launch,\n"
                             "    inout RayQueryContext queries,\n    in ShaderMainResources resources);")) == true);
    CHECK(description.contains(QStringLiteral("struct RayLaunch")) == true);
    CHECK(description.contains(QStringLiteral("SceneQuery TraceClosest(")) == true);
    CHECK(description.contains(QStringLiteral("declaration unavailable")) == false);
    CHECK(description.contains(QStringLiteral("Legacy ray interface")) == false);
    REQUIRE(document.Undo() == true);
    REQUIRE(document.Undo() == true);
    CHECK(document.GetFiles() == originalFiles);
    REQUIRE(document.Redo() == true);
    REQUIRE(document.Redo() == true);
    QStringList saved;
    REQUIRE(document.Save(saved) == RenderGraphDocumentStatus::Ok);
    RenderGraphDocument loaded;
    REQUIRE(loaded.Load(package, ROOT_GRAPH) == RenderGraphDocumentStatus::Ok);
    CHECK(GetRayTechnique(loaded) == technique);
    CHECK(loaded.GetDraft(sourceFile) == source);
}

TEST_CASE("converting a compute node regenerates only untouched generated kernels in one undo step",
          "[editor][render-graph][pipeline][scene-compute]")
{
    QTemporaryDir project;
    const QString package = MakePackage(project);
    RenderGraphDocument document;
    REQUIRE(document.Load(package, ROOT_GRAPH) == RenderGraphDocumentStatus::Ok);
    const QJsonObject generic =
        AddComputeShader(MakePipelineNode(QStringLiteral("ComputePipeline"), QStringLiteral("work")));
    REQUIRE(document.AddNode(ROOT_GRAPH, DEFAULT_CONFIGURATION, generic) == RenderGraphDocumentStatus::Ok);
    REQUIRE(document.ApplyPipeline(ROOT_GRAPH, DEFAULT_CONFIGURATION, generic) == RenderGraphDocumentStatus::Ok);
    const QJsonObject created = GetNode(document, QStringLiteral("work"));
    const QString programName =
        created.value(QStringLiteral("shaders")).toArray().at(0).toObject().value(QStringLiteral("program")).toString();
    const QString sourceFile = GetProgram(document, programName).value(QStringLiteral("source")).toString();
    const QByteArray genericSource = document.GetDraft(sourceFile);

    SECTION("an untouched kernel follows the profile")
    {
        QJsonObject scene;
        REQUIRE(MakeSceneComputeNode(created, scene) == true);
        const uint64 revision = document.GetRevision();
        REQUIRE(document.ReplaceNode(ROOT_GRAPH, DEFAULT_CONFIGURATION, scene) == RenderGraphDocumentStatus::Ok);
        CHECK(document.GetRevision() == revision + 1);
        CHECK(GetProgram(document, programName).value(QStringLiteral("output")) == QStringLiteral("Radiance"));
        CHECK(document.GetDraft(sourceFile).contains("SceneContext scene") == true);
        CHECK(GetRayTechnique(document).value(QStringLiteral("scene_interface")).isObject() == true);
        QJsonObject withoutScene = scene;
        QJsonArray inputs = scene.value(QStringLiteral("inputs")).toArray();
        inputs.removeFirst();
        withoutScene.insert(QStringLiteral("inputs"), inputs);
        REQUIRE(document.ReplaceNode(ROOT_GRAPH, DEFAULT_CONFIGURATION, ApplyComputeProfile(scene, withoutScene)) ==
                RenderGraphDocumentStatus::Ok);
        CHECK(GetProgram(document, programName).value(QStringLiteral("output")).toString().isEmpty() == true);
        CHECK(document.GetDraft(sourceFile) == genericSource);
        REQUIRE(document.Undo() == true);
        REQUIRE(document.Undo() == true);
        CHECK(document.GetDraft(sourceFile) == genericSource);
        CHECK(IsSceneComputeNode(GetNode(document, QStringLiteral("work"))) == false);
    }
    SECTION("an authored kernel keeps its bytes and signature")
    {
        const QByteArray authored = genericSource + "// authored\n";
        REQUIRE(document.SetText(sourceFile, authored) == RenderGraphDocumentStatus::Ok);
        QJsonObject scene;
        REQUIRE(MakeSceneComputeNode(created, scene) == true);
        REQUIRE(document.ReplaceNode(ROOT_GRAPH, DEFAULT_CONFIGURATION, scene) == RenderGraphDocumentStatus::Ok);
        CHECK(document.GetDraft(sourceFile) == authored);
        CHECK(GetProgram(document, programName).value(QStringLiteral("output")).toString().isEmpty() == true);
    }
}

TEST_CASE("shared ray callbacks expose traversal selection in the canvas pipeline editor",
          "[editor][render-graph][pipeline][scene-compute]")
{
    QJsonObject node = MakePipelineNode(QStringLiteral("ComputePipeline"), QStringLiteral("trace"));
    node.insert(QStringLiteral("inputs"),
                QJsonArray{QJsonObject{{QStringLiteral("id"), QStringLiteral("scene")},
                                       {QStringLiteral("type"), QStringLiteral("Scene")},
                                       {QStringLiteral("required"), true}}});
    node.insert(QStringLiteral("state"), QJsonObject{});
    node.insert(QStringLiteral("invocation"),
                QJsonObject{{QStringLiteral("dimensions"), QStringLiteral("ColorTarget")}});
    QJsonArray shaders;
    for (const QString& stage :
         {QStringLiteral("ray_generation"), QStringLiteral("miss"), QStringLiteral("closest_hit")})
    {
        shaders.append(QJsonObject{{QStringLiteral("id"), stage},
                                   {QStringLiteral("stage"), stage},
                                   {QStringLiteral("program"), QStringLiteral("Program")}});
    }
    node.insert(QStringLiteral("shaders"), shaders);
    RenderGraphPipelineEditor editor(node);
    editor.ShowParts();
    QComboBox* traversal = editor.findChild<QComboBox*>(QStringLiteral("renderGraphTraversal"));
    REQUIRE(traversal != nullptr);
    CHECK(traversal->currentData().toString().isEmpty() == true);
    QJsonObject applied;
    QObject::connect(&editor, &RenderGraphPipelineEditor::Edited, &editor, [&applied](const QJsonObject& candidate) {
        applied = candidate;
    });
    traversal->setCurrentIndex(traversal->findData(QStringLiteral("TriangleLoop")));
    CHECK(applied.value(QStringLiteral("invocation")).toObject().value(QStringLiteral("traversal")) ==
          QStringLiteral("TriangleLoop"));
    CHECK(applied.value(QStringLiteral("shaders")) == shaders);
    traversal->setCurrentIndex(traversal->findData(QStringLiteral("ComputeBvh")));
    CHECK(applied.value(QStringLiteral("invocation")).toObject().value(QStringLiteral("traversal")) ==
          QStringLiteral("ComputeBvh"));
    CHECK(applied.value(QStringLiteral("shaders")) == shaders);
    traversal->setCurrentIndex(traversal->findData(QStringLiteral("NativeQuery")));
    CHECK(applied.value(QStringLiteral("invocation")).toObject().value(QStringLiteral("traversal")) ==
          QStringLiteral("NativeQuery"));
    traversal->setCurrentIndex(0);
    CHECK(applied == node);
}

TEST_CASE("logical ray nodes select execution independently in the canvas editor",
          "[editor][render-graph][pipeline][ray-invocation]")
{
    const QJsonObject node = MakePipelineNode(QStringLiteral("RayTracingPipeline"), QStringLiteral("trace"));
    RenderGraphPipelineEditor editor(node);
    editor.ShowParts();
    QComboBox* execution = editor.findChild<QComboBox*>(QStringLiteral("renderGraphRayInvocationType"));
    QComboBox* traversal = editor.findChild<QComboBox*>(QStringLiteral("renderGraphTraversal"));
    QLineEdit* source = editor.findChild<QLineEdit*>(QStringLiteral("renderGraphTraversalSource"));
    REQUIRE(execution != nullptr);
    REQUIRE(traversal != nullptr);
    REQUIRE(source != nullptr);
    CHECK(execution->currentData() == QStringLiteral("Compute"));
    QJsonObject applied;
    QObject::connect(&editor, &RenderGraphPipelineEditor::Edited, &editor, [&applied](const QJsonObject& candidate) {
        applied = candidate;
    });
    execution->setCurrentIndex(execution->findData(QStringLiteral("RayTracing")));
    CHECK(applied.value(QStringLiteral("kind")) == QStringLiteral("RayTracingPipeline"));
    CHECK(applied.value(QStringLiteral("invocation")).toObject().value(QStringLiteral("type")) ==
          QStringLiteral("RayTracing"));
    CHECK(traversal->isEnabled() == false);
    execution->setCurrentIndex(execution->findData(QStringLiteral("Compute")));
    CHECK(applied.value(QStringLiteral("kind")) == QStringLiteral("RayTracingPipeline"));
    CHECK(traversal->currentData() == QStringLiteral("TriangleLoop"));
    traversal->setCurrentIndex(traversal->findData(QStringLiteral("NativeQuery")));
    CHECK(applied.value(QStringLiteral("invocation")).toObject().value(QStringLiteral("traversal")) ==
          QStringLiteral("NativeQuery"));
    source->setText(QStringLiteral("queries/custom.slang"));
    traversal->setCurrentIndex(traversal->findData(QStringLiteral("Custom")));
    CHECK(source->isEnabled() == true);
    CHECK(applied.value(QStringLiteral("invocation")).toObject().value(QStringLiteral("traversal_source")) ==
          QStringLiteral("queries/custom.slang"));
    execution->setCurrentIndex(execution->findData(QStringLiteral("RayTracing")));
    CHECK(applied.value(QStringLiteral("invocation")).toObject().contains(QStringLiteral("traversal")) == false);
    CHECK(applied.value(QStringLiteral("invocation")).toObject().contains(QStringLiteral("traversal_source")) == false);
}

TEST_CASE("compute ray nodes bind a query slot provider in the canvas editor",
          "[editor][render-graph][pipeline][ray-invocation]")
{
    QJsonObject node = MakePipelineNode(QStringLiteral("RayTracingPipeline"), QStringLiteral("trace"));
    node.insert(QStringLiteral("invocation"),
                QJsonObject{{QStringLiteral("type"), QStringLiteral("Compute")},
                            {QStringLiteral("traversal"), QStringLiteral("Provider")},
                            {QStringLiteral("query_slot"), QStringLiteral("SceneTriangles")},
                            {QStringLiteral("query_provider"), QStringLiteral("Loop")}});
    RenderGraphPipelineEditor editor(node);
    editor.ShowParts();
    QComboBox* execution = editor.findChild<QComboBox*>(QStringLiteral("renderGraphRayInvocationType"));
    QComboBox* traversal = editor.findChild<QComboBox*>(QStringLiteral("renderGraphTraversal"));
    QLineEdit* slot = editor.findChild<QLineEdit*>(QStringLiteral("renderGraphQuerySlot"));
    QLineEdit* provider = editor.findChild<QLineEdit*>(QStringLiteral("renderGraphQueryProvider"));
    REQUIRE(execution != nullptr);
    REQUIRE(traversal != nullptr);
    REQUIRE(slot != nullptr);
    REQUIRE(provider != nullptr);
    // An authored binding loads into enabled fields.
    CHECK(traversal->currentData() == QStringLiteral("Provider"));
    CHECK(slot->text() == QStringLiteral("SceneTriangles"));
    CHECK(provider->text() == QStringLiteral("Loop"));
    CHECK(slot->isEnabled() == true);
    CHECK(provider->isEnabled() == true);
    QJsonObject applied;
    QObject::connect(&editor, &RenderGraphPipelineEditor::Edited, &editor, [&applied](const QJsonObject& candidate) {
        applied = candidate;
    });
    const auto getInvocation = [&applied]() { return applied.value(QStringLiteral("invocation")).toObject(); };
    provider->setText(QStringLiteral("Bvh"));
    Q_EMIT provider->editingFinished();
    CHECK(getInvocation().value(QStringLiteral("query_provider")) == QStringLiteral("Bvh"));
    CHECK(getInvocation().value(QStringLiteral("query_slot")) == QStringLiteral("SceneTriangles"));
    // An empty provider leaves the choice to the slot default.
    provider->clear();
    Q_EMIT provider->editingFinished();
    CHECK(getInvocation().contains(QStringLiteral("query_provider")) == false);
    CHECK(getInvocation().value(QStringLiteral("traversal")) == QStringLiteral("Provider"));
    // Another strategy drops the binding fields and disables them.
    traversal->setCurrentIndex(traversal->findData(QStringLiteral("ComputeBvh")));
    CHECK(getInvocation().value(QStringLiteral("traversal")) == QStringLiteral("ComputeBvh"));
    CHECK(getInvocation().contains(QStringLiteral("query_slot")) == false);
    CHECK(slot->isEnabled() == false);
    CHECK(provider->isEnabled() == false);
    // Selecting the provider strategy again restores the slot typed in the field.
    provider->setText(QStringLiteral("Loop"));
    traversal->setCurrentIndex(traversal->findData(QStringLiteral("Provider")));
    CHECK(getInvocation().value(QStringLiteral("query_slot")) == QStringLiteral("SceneTriangles"));
    CHECK(getInvocation().value(QStringLiteral("query_provider")) == QStringLiteral("Loop"));
    // Hardware RT owns its traversal, so the binding fields leave with it.
    execution->setCurrentIndex(execution->findData(QStringLiteral("RayTracing")));
    CHECK(getInvocation().contains(QStringLiteral("traversal")) == false);
    CHECK(getInvocation().contains(QStringLiteral("query_slot")) == false);
    CHECK(getInvocation().contains(QStringLiteral("query_provider")) == false);
    CHECK(slot->isEnabled() == false);
}

TEST_CASE("scene compute callback programs use scene stubs and survive document save and undo",
          "[editor][render-graph][pipeline][scene-compute]")
{
    QTemporaryDir project;
    const QString package = MakePackage(project);
    RenderGraphDocument document;
    REQUIRE(document.Load(package, ROOT_GRAPH) == RenderGraphDocumentStatus::Ok);
    QJsonObject node;
    REQUIRE(MakeSceneComputeNode(MakePipelineNode(QStringLiteral("ComputePipeline"), QStringLiteral("trace")), node) ==
            true);
    QJsonArray shaders;
    for (const QString& stage :
         {QStringLiteral("ray_generation"), QStringLiteral("miss"), QStringLiteral("closest_hit")})
    {
        shaders.append(QJsonObject{{QStringLiteral("id"), stage},
                                   {QStringLiteral("stage"), stage},
                                   {QStringLiteral("program"), QStringLiteral("Program")}});
    }
    node.insert(QStringLiteral("shaders"), shaders);
    QJsonObject invocation = node.value(QStringLiteral("invocation")).toObject();
    invocation.insert(QStringLiteral("traversal"), QStringLiteral("TriangleLoop"));
    node.insert(QStringLiteral("invocation"), invocation);
    REQUIRE(document.AddNode(ROOT_GRAPH, DEFAULT_CONFIGURATION, node) == RenderGraphDocumentStatus::Ok);
    REQUIRE(document.ApplyPipeline(ROOT_GRAPH, DEFAULT_CONFIGURATION, node) == RenderGraphDocumentStatus::Ok);
    const QJsonObject applied = GetNode(document, QStringLiteral("trace"));
    for (const QJsonValueConstRef shader : applied.value(QStringLiteral("shaders")).toArray())
    {
        const QJsonObject program = GetProgram(document, shader.toObject().value(QStringLiteral("program")).toString());
        const QString stage = program.value(QStringLiteral("stage")).toString();
        CHECK(
            program.value(QStringLiteral("output")) ==
            (stage == QStringLiteral("ray_generation") ? QStringLiteral("Radiance") : QStringLiteral("ScenePayload")));
        CHECK(document.GetDraft(program.value(QStringLiteral("source")).toString()).contains("SceneContext scene") ==
              true);
    }
    REQUIRE(document.Undo() == true);
    REQUIRE(document.Redo() == true);
    CHECK(GetNode(document, QStringLiteral("trace")) == applied);
    QStringList saved;
    REQUIRE(document.Save(saved) == RenderGraphDocumentStatus::Ok);
    RenderGraphDocument reloaded;
    REQUIRE(reloaded.Load(package, ROOT_GRAPH) == RenderGraphDocumentStatus::Ok);
    CHECK(GetNode(reloaded, QStringLiteral("trace")) == applied);
}

TEST_CASE("compute program assignments reject duplicate stages", "[editor][render-graph][shader-creation]")
{
    QTemporaryDir project;
    const QString package = MakePackage(project);
    RenderGraphDocument document;
    REQUIRE(document.Load(package, ROOT_GRAPH) == RenderGraphDocumentStatus::Ok);
    const QString identity = QStringLiteral("preprocess");
    QJsonObject node = MakePipelineNode(QStringLiteral("ComputePipeline"), identity);
    REQUIRE(document.AddNode(ROOT_GRAPH, DEFAULT_CONFIGURATION, node) == RenderGraphDocumentStatus::Ok);
    QJsonArray shaders{QJsonObject{{QStringLiteral("id"), QStringLiteral("preprocess")},
                                   {QStringLiteral("stage"), QStringLiteral("compute")},
                                   {QStringLiteral("program"), QStringLiteral("Program")}}};
    node.insert(QStringLiteral("shaders"), shaders);
    QString error;
    REQUIRE(document.ApplyPipeline(ROOT_GRAPH, DEFAULT_CONFIGURATION, node, &error) == RenderGraphDocumentStatus::Ok);
    node = GetNode(document, identity);

    RenderGraphPipelineEditor editor(node);
    QPushButton* add = editor.findChild<QPushButton*>(QStringLiteral("renderGraphAdd_shaders"));
    REQUIRE(add != nullptr);
    CHECK(add->isEnabled() == false);
    CHECK(add->toolTip().contains(QStringLiteral("shared shader file")) == true);
    QPushButton* shared = editor.findChild<QPushButton*>(QStringLiteral("renderGraphNewSharedShaderFromShaders"));
    REQUIRE(shared != nullptr);
    CHECK(shared->isEnabled() == true);

    const uint64 revision = document.GetRevision();
    const QStringList files = document.GetFiles();
    shaders = node.value(QStringLiteral("shaders")).toArray();
    shaders.append(QJsonObject{{QStringLiteral("id"), QStringLiteral("common")},
                               {QStringLiteral("stage"), QStringLiteral("compute")},
                               {QStringLiteral("program"), QStringLiteral("Program")}});
    node.insert(QStringLiteral("shaders"), shaders);
    CHECK(document.ApplyPipeline(ROOT_GRAPH, DEFAULT_CONFIGURATION, node, &error) ==
          RenderGraphDocumentStatus::InvalidEdit);
    CHECK(error.contains(QStringLiteral("Stage 'compute' already has a program")) == true);
    CHECK(document.GetRevision() == revision);
    CHECK(document.GetFiles() == files);
}

TEST_CASE("Add Shader grows exhausted budgets with sources as one undoable edit",
          "[editor][render-graph][pipeline][shader-creation]")
{
    QTemporaryDir project;
    const QString package = MakePackage(project);
    RenderGraphDocument document;
    REQUIRE(document.Load(package, ROOT_GRAPH) == RenderGraphDocumentStatus::Ok);
    const QString manifestFile = QStringLiteral("main.lushader.json");
    QJsonObject manifest = QJsonDocument::fromJson(document.GetDraft(manifestFile)).object();
    qsizetype existingProgramCount = 30;
    SECTION("original 30-program project") {}
    SECTION("cross the former 32-program ceiling")
    {
        existingProgramCount = 32;
    }
    QJsonArray programs = manifest.value(QStringLiteral("programs")).toArray();
    while (programs.size() < existingProgramCount)
    {
        QJsonObject program = programs.at(0).toObject();
        program.insert(QStringLiteral("id"), QStringLiteral("Existing%1").arg(programs.size()));
        programs.append(program);
    }
    manifest.insert(QStringLiteral("programs"), programs);
    QJsonObject budgets = manifest.value(QStringLiteral("budgets")).toObject();
    budgets.insert(QStringLiteral("programs"), existingProgramCount);
    // A legacy artifact budget below the grown programs times profiles neither blocks creation nor survives it:
    // target artifacts are derived from programs and profiles.
    constexpr qsizetype LEGACY_ARTIFACT_BUDGET = 64;
    budgets.insert(QStringLiteral("artifacts"), LEGACY_ARTIFACT_BUDGET);
    manifest.insert(QStringLiteral("budgets"), budgets);
    REQUIRE(document.SetText(manifestFile, EncodeCanonicalJson(manifest)) == RenderGraphDocumentStatus::Ok);
    const QJsonObject node = MakePipelineNode(QStringLiteral("RayTracingPipeline"), QStringLiteral("trace"));
    REQUIRE(document.AddNode(ROOT_GRAPH, DEFAULT_CONFIGURATION, node) == RenderGraphDocumentStatus::Ok);
    const QStringList beforeFiles = document.GetFiles();
    const QByteArray beforeGraph = document.GetDraft(ROOT_GRAPH);
    const QByteArray beforeManifest = document.GetDraft(manifestFile);
    const uint64 revision = document.GetRevision();
    QJsonObject candidate;
    QString error;
    RenderGraphDocumentStatus status = RenderGraphDocumentStatus::InvalidEdit;
    {
        RenderGraphPipelineEditor editor(node);
        QObject::connect(&editor, &RenderGraphPipelineEditor::Edited, &editor, [&](const QJsonObject& edited) {
            candidate = edited;
            status = document.ApplyPipeline(ROOT_GRAPH, DEFAULT_CONFIGURATION, candidate, &error);
        });
        QPushButton* add = editor.findChild<QPushButton*>(QStringLiteral("renderGraphAdd_shaders"));
        REQUIRE(add != nullptr);
        add->click();
        REQUIRE(status == RenderGraphDocumentStatus::Ok);
        CHECK(error.isEmpty() == true);
    }
    CHECK(document.GetRevision() == revision + 1);
    QJsonObject applied = GetNode(document, QStringLiteral("trace"));
    // Add the other triangle callbacks too: all three grow the shared manifest as needed.
    for (const QString& stage : {QStringLiteral("miss"), QStringLiteral("closest_hit")})
    {
        QJsonArray shaders = applied.value(QStringLiteral("shaders")).toArray();
        shaders.append(QJsonObject{{QStringLiteral("id"), stage},
                                   {QStringLiteral("stage"), stage},
                                   {QStringLiteral("program"), QStringLiteral("Program")}});
        applied.insert(QStringLiteral("shaders"), shaders);
        REQUIRE(document.ApplyPipeline(ROOT_GRAPH, DEFAULT_CONFIGURATION, applied, &error) ==
                RenderGraphDocumentStatus::Ok);
        applied = GetNode(document, QStringLiteral("trace"));
    }
    const QJsonObject createdManifest = QJsonDocument::fromJson(document.GetDraft(manifestFile)).object();
    constexpr qsizetype TRIANGLE_STAGE_COUNT = 3;
    const qsizetype requiredPrograms = existingProgramCount + TRIANGLE_STAGE_COUNT;
    CHECK(createdManifest.value(QStringLiteral("programs")).toArray().size() == requiredPrograms);
    const QJsonObject createdBudgets = createdManifest.value(QStringLiteral("budgets")).toObject();
    CHECK(createdBudgets.value(QStringLiteral("programs")).toInteger() == requiredPrograms);
    CHECK(createdBudgets.contains(QStringLiteral("artifacts")) == false);
    CHECK(createdBudgets.contains(QStringLiteral("pipelines")) == false);
    CHECK(createdBudgets.value(QStringLiteral("configurations")) == budgets.value(QStringLiteral("configurations")));
    const QByteArray createdManifestBytes = document.GetDraft(manifestFile);
    QStringList saved;
    REQUIRE(document.Save(saved) == RenderGraphDocumentStatus::Ok);
    RenderGraphDocument reloaded;
    REQUIRE(reloaded.Load(package, ROOT_GRAPH) == RenderGraphDocumentStatus::Ok);
    CHECK(reloaded.GetDraft(manifestFile) == createdManifestBytes);
    for (qsizetype index = 0; index < TRIANGLE_STAGE_COUNT; ++index)
    {
        REQUIRE(document.Undo() == true);
    }
    CHECK(document.GetDraft(ROOT_GRAPH) == beforeGraph);
    CHECK(document.GetDraft(manifestFile) == beforeManifest);
    CHECK(document.GetFiles() == beforeFiles);
    for (qsizetype index = 0; index < TRIANGLE_STAGE_COUNT; ++index)
    {
        REQUIRE(document.Redo() == true);
    }
    CHECK(document.GetDraft(manifestFile) == createdManifestBytes);
}

TEST_CASE("shader authoring preserves larger budgets and assignments at capacity",
          "[editor][render-graph][pipeline][shader-creation]")
{
    QTemporaryDir project;
    RenderGraphDocument document;
    REQUIRE(document.Load(MakePackage(project), ROOT_GRAPH) == RenderGraphDocumentStatus::Ok);
    const QString manifestFile = QStringLiteral("main.lushader.json");
    QJsonObject manifest = QJsonDocument::fromJson(document.GetDraft(manifestFile)).object();
    QJsonObject budgets = manifest.value(QStringLiteral("budgets")).toObject();
    QJsonObject node = MakePipelineNode(QStringLiteral("GraphicsPipeline"), QStringLiteral("work"));
    QString program = QStringLiteral("Program");
    SECTION("creation preserves larger authored budgets")
    {
        constexpr uint64 LARGE_PROGRAM_BUDGET = uint64{1} << 40;
        budgets.insert(QStringLiteral("programs"), static_cast<float64>(LARGE_PROGRAM_BUDGET));
    }
    SECTION("assignment at the artifact ceiling creates no program or budget edit")
    {
        QJsonArray programs = manifest.value(QStringLiteral("programs")).toArray();
        constexpr qsizetype PROGRAM_COUNT_AT_ARTIFACT_LIMIT = 64;
        while (programs.size() < PROGRAM_COUNT_AT_ARTIFACT_LIMIT)
        {
            QJsonObject existing = programs.at(0).toObject();
            existing.insert(QStringLiteral("id"), QStringLiteral("Existing%1").arg(programs.size()));
            programs.append(existing);
        }
        manifest.insert(QStringLiteral("programs"), programs);
        budgets.insert(QStringLiteral("programs"), PROGRAM_COUNT_AT_ARTIFACT_LIMIT);
        budgets.insert(QStringLiteral("artifacts"), PROGRAM_COUNT_AT_ARTIFACT_LIMIT * 2);
        program = QStringLiteral("Geometry");
    }
    manifest.insert(QStringLiteral("budgets"), budgets);
    REQUIRE(document.SetText(manifestFile, EncodeCanonicalJson(manifest)) == RenderGraphDocumentStatus::Ok);
    REQUIRE(document.AddNode(ROOT_GRAPH, DEFAULT_CONFIGURATION, node) == RenderGraphDocumentStatus::Ok);
    node.insert(QStringLiteral("shaders"),
                QJsonArray{QJsonObject{{QStringLiteral("id"), QStringLiteral("vertex")},
                                       {QStringLiteral("stage"), QStringLiteral("vertex")},
                                       {QStringLiteral("program"), program}}});
    QString error;
    REQUIRE(document.ApplyPipeline(ROOT_GRAPH, DEFAULT_CONFIGURATION, node, &error) == RenderGraphDocumentStatus::Ok);
    CHECK(error.isEmpty() == true);
    const QJsonObject after = QJsonDocument::fromJson(document.GetDraft(manifestFile)).object();
    QJsonObject expectedBudgets = budgets;
    if (program != QStringLiteral("Geometry"))
    {
        // Creation rewrites the budgets and drops the legacy derived fields; authored values are kept.
        expectedBudgets.remove(QStringLiteral("artifacts"));
        expectedBudgets.remove(QStringLiteral("pipelines"));
    }
    CHECK(after.value(QStringLiteral("budgets")).toObject() == expectedBudgets);
    if (program == QStringLiteral("Geometry"))
    {
        CHECK(after == manifest);
    }
}

TEST_CASE("generated shader row renames avoid programs in other graph scopes",
          "[editor][render-graph][pipeline][shader-creation]")
{
    QTemporaryDir project;
    const QString package = MakePackage(project);
    RenderGraphDocument document;
    REQUIRE(document.Load(package, ROOT_GRAPH) == RenderGraphDocumentStatus::Ok);
    QJsonObject node = MakePipelineNode(QStringLiteral("ComputePipeline"), QStringLiteral("work"));
    REQUIRE(document.AddNode(ROOT_GRAPH, DEFAULT_CONFIGURATION, node) == RenderGraphDocumentStatus::Ok);
    REQUIRE(document.AddNode(LIBRARY, QStringLiteral("ColorAndDepth"), node) == RenderGraphDocumentStatus::Ok);
    const auto assignShader = [&document](const QString& file,
                                          const QString& configuration,
                                          QJsonObject candidate,
                                          const QString& identity,
                                          const QString& program) {
        candidate.insert(QStringLiteral("shaders"),
                         QJsonArray{QJsonObject{{QStringLiteral("id"), identity},
                                                {QStringLiteral("stage"), QStringLiteral("compute")},
                                                {QStringLiteral("program"), program}}});
        QString error;
        REQUIRE(document.ApplyPipeline(file, configuration, candidate, &error) == RenderGraphDocumentStatus::Ok);
    };
    assignShader(LIBRARY, QStringLiteral("ColorAndDepth"), node, QStringLiteral("kernel"), QStringLiteral("Program"));
    assignShader(ROOT_GRAPH, DEFAULT_CONFIGURATION, node, QStringLiteral("shader"), QStringLiteral("Program"));
    const QByteArray imported = document.GetDraft(LIBRARY);
    const QByteArray sharedSource = document.GetDraft(QStringLiteral("work_kernel.lusl"));
    const QByteArray authored("// preserve authored source through a generated rename\n");
    REQUIRE(document.SetText(QStringLiteral("work_shader.lusl"), authored) == RenderGraphDocumentStatus::Ok);
    assignShader(ROOT_GRAPH,
                 DEFAULT_CONFIGURATION,
                 GetNode(document, QStringLiteral("work")),
                 QStringLiteral("kernel"),
                 QStringLiteral("Shader_work_shader"));
    CHECK(document.GetDraft(LIBRARY) == imported);
    CHECK(document.GetDraft(QStringLiteral("work_kernel.lusl")) == sharedSource);
    CHECK(document.GetDraft(QStringLiteral("work_kernel_2.lusl")) == authored);
    CHECK(GetNode(document, QStringLiteral("work"))
              .value(QStringLiteral("shaders"))
              .toArray()
              .at(0)
              .toObject()
              .value(QStringLiteral("program"))
              .toString() == QStringLiteral("Shader_work_kernel_2"));
    REQUIRE(document.Undo() == true);
    CHECK(document.GetDraft(QStringLiteral("work_shader.lusl")) == authored);
    REQUIRE(document.Redo() == true);
    CHECK(document.GetDraft(QStringLiteral("work_kernel_2.lusl")) == authored);
}

TEST_CASE("program assignment failure names the shared manifest and offers a working repair",
          "[editor][render-graph][pipeline][shader-creation]")
{
    QTemporaryDir project;
    const QString package = MakePackage(project);
    RenderGraphDocument document;
    REQUIRE(document.Load(package, ROOT_GRAPH) == RenderGraphDocumentStatus::Ok);
    QJsonObject node = MakePipelineNode(QStringLiteral("ComputePipeline"), QStringLiteral("work"));
    REQUIRE(document.AddNode(ROOT_GRAPH, DEFAULT_CONFIGURATION, node) == RenderGraphDocumentStatus::Ok);
    QJsonObject shader{{QStringLiteral("id"), QStringLiteral("kernel")},
                       {QStringLiteral("stage"), QStringLiteral("compute")},
                       {QStringLiteral("program"), QStringLiteral("Geometry")}};
    node.insert(QStringLiteral("shaders"), QJsonArray{shader});
    const uint64 revision = document.GetRevision();
    QString error;
    CHECK(document.ApplyPipeline(ROOT_GRAPH, DEFAULT_CONFIGURATION, node, &error) ==
          RenderGraphDocumentStatus::InvalidEdit);
    CHECK(document.GetRevision() == revision);
    CHECK(error.contains(QStringLiteral("Geometry")) == true);
    CHECK(error.contains(QStringLiteral("main.lushader.json")) == true);
    CHECK(error.contains(QStringLiteral("package-wide")) == true);
    CHECK(error.contains(QStringLiteral("Set program to Program")) == true);
    shader.insert(QStringLiteral("program"), QStringLiteral("Program"));
    node.insert(QStringLiteral("shaders"), QJsonArray{shader});
    REQUIRE(document.ApplyPipeline(ROOT_GRAPH, DEFAULT_CONFIGURATION, node, &error) == RenderGraphDocumentStatus::Ok);
    CHECK(error.isEmpty() == true);
}

TEST_CASE("generated program names skip external source conflicts without overwriting files",
          "[editor][render-graph][pipeline][shader-creation]")
{
    QTemporaryDir project;
    const QString package = MakePackage(project);
    RenderGraphDocument document;
    REQUIRE(document.Load(package, ROOT_GRAPH) == RenderGraphDocumentStatus::Ok);
    const QByteArray external("// external source\n");
    QFile source(QDir(package).filePath(QStringLiteral("work_kernel.lusl")));
    REQUIRE(source.open(QIODevice::WriteOnly) == true);
    REQUIRE(source.write(external) == external.size());
    source.close();
    QJsonObject node = MakePipelineNode(QStringLiteral("ComputePipeline"), QStringLiteral("work"));
    REQUIRE(document.AddNode(ROOT_GRAPH, DEFAULT_CONFIGURATION, node) == RenderGraphDocumentStatus::Ok);
    node.insert(QStringLiteral("shaders"),
                QJsonArray{QJsonObject{{QStringLiteral("id"), QStringLiteral("kernel")},
                                       {QStringLiteral("stage"), QStringLiteral("compute")},
                                       {QStringLiteral("program"), QStringLiteral("Program")}}});
    REQUIRE(document.ApplyPipeline(ROOT_GRAPH, DEFAULT_CONFIGURATION, node) == RenderGraphDocumentStatus::Ok);
    CHECK(document.GetFiles().contains(QStringLiteral("work_kernel_2.lusl")) == true);
    REQUIRE(source.open(QIODevice::ReadOnly) == true);
    CHECK(source.readAll() == external);
}

TEST_CASE("scene technique budget failure gives the exact manifest setting and required value",
          "[editor][render-graph][pipeline][shader-creation]")
{
    QTemporaryDir project;
    const QString package = MakePackage(project);
    RenderGraphDocument document;
    REQUIRE(document.Load(package, ROOT_GRAPH) == RenderGraphDocumentStatus::Ok);
    const QString manifestFile = QStringLiteral("main.lushader.json");
    QJsonObject manifest = QJsonDocument::fromJson(document.GetDraft(manifestFile)).object();
    const qsizetype requiredCount = manifest.value(QStringLiteral("techniques")).toArray().size() + 1;
    QJsonObject budgets = manifest.value(QStringLiteral("budgets")).toObject();
    budgets.insert(QStringLiteral("configurations"), requiredCount - 1);
    manifest.insert(QStringLiteral("budgets"), budgets);
    REQUIRE(document.SetText(manifestFile, EncodeCanonicalJson(manifest)) == RenderGraphDocumentStatus::Ok);
    QJsonObject node = MakePipelineNode(QStringLiteral("RayTracingPipeline"), QStringLiteral("trace"));
    REQUIRE(document.AddNode(ROOT_GRAPH, DEFAULT_CONFIGURATION, node) == RenderGraphDocumentStatus::Ok);
    node.insert(QStringLiteral("shaders"),
                QJsonArray{QJsonObject{{QStringLiteral("id"), QStringLiteral("raygen")},
                                       {QStringLiteral("stage"), QStringLiteral("ray_generation")},
                                       {QStringLiteral("program"), QStringLiteral("Program")}}});
    const uint64 revision = document.GetRevision();
    QString error;
    CHECK(document.ApplyPipeline(ROOT_GRAPH, DEFAULT_CONFIGURATION, node, &error) ==
          RenderGraphDocumentStatus::Capacity);
    CHECK(document.GetRevision() == revision);
    CHECK(error.contains(manifestFile) == true);
    CHECK(error.contains(QStringLiteral("increase budgets.configurations to %1").arg(requiredCount)) == true);
    budgets.insert(QStringLiteral("configurations"), requiredCount);
    manifest.insert(QStringLiteral("budgets"), budgets);
    REQUIRE(document.SetText(manifestFile, EncodeCanonicalJson(manifest)) == RenderGraphDocumentStatus::Ok);
    CHECK(document.ApplyPipeline(ROOT_GRAPH, DEFAULT_CONFIGURATION, node, &error) == RenderGraphDocumentStatus::Ok);
}

TEST_CASE("pipeline parts wrap in a narrow panel instead of truncating", "[editor][render-graph][pipeline][layout]")
{
    constexpr int NARROW_WIDTH = 260;
    constexpr int PART_COUNT = 5;
    QJsonObject node = MakePipelineNode(QStringLiteral("RayTracingPipeline"), QStringLiteral("trace"));
    QJsonArray shaders;
    for (const QString& stage :
         {QStringLiteral("ray_generation"), QStringLiteral("miss"), QStringLiteral("closest_hit")})
    {
        shaders.append(QJsonObject{{QStringLiteral("id"), stage},
                                   {QStringLiteral("stage"), stage},
                                   {QStringLiteral("program"), QStringLiteral("Shader_raytracingpipeline_") + stage}});
    }
    node.insert(QStringLiteral("shaders"), shaders);
    RenderGraphPipelineEditor editor(node);
    editor.ShowParts();
    editor.resize(NARROW_WIDTH, editor.heightForWidth(NARROW_WIDTH) > 0 ? editor.heightForWidth(NARROW_WIDTH) : 600);
    editor.show();
    QApplication::processEvents();
    QWidget* overview = editor.findChild<QWidget*>(QStringLiteral("renderGraphNodeParts"));
    REQUIRE(overview != nullptr);
    QSet<int> rows;
    for (int index = 0; index < PART_COUNT; ++index)
    {
        QToolButton* part = editor.findChild<QToolButton*>(QStringLiteral("renderGraphPart_") + QString::number(index));
        REQUIRE(part != nullptr);
        INFO(part->text().toStdString());
        // Each part keeps its whole label and stays inside the panel.
        CHECK(part->width() >= part->sizeHint().width());
        CHECK(part->mapTo(&editor, part->rect().bottomRight()).x() < NARROW_WIDTH);
        rows.insert(part->mapTo(&editor, QPoint(0, 0)).y());
    }
    // Six parts cannot share one 260 px row, so they wrap.
    CHECK(rows.size() > 1);
    for (const QString& stage :
         {QStringLiteral("ray_generation"), QStringLiteral("miss"), QStringLiteral("closest_hit")})
    {
        QToolButton* chip = editor.findChild<QToolButton*>(QStringLiteral("renderGraphShaderPart_") + stage);
        REQUIRE(chip != nullptr);
        INFO(stage.toStdString());
        CHECK(chip->mapTo(&editor, chip->rect().bottomRight()).x() < NARROW_WIDTH);
        CHECK(chip->toolTip().contains(QStringLiteral("Shader_raytracingpipeline_") + stage) == true);
    }
}

TEST_CASE("pipeline parts show only their own help and say in one line when they are empty",
          "[editor][render-graph][pipeline][node-details]")
{
    QJsonObject node = MakePipelineNode(QStringLiteral("ComputePipeline"), QStringLiteral("work"));
    node.insert(QStringLiteral("outputs"), QJsonArray{});
    RenderGraphPipelineEditor editor(node);
    editor.show();
    QApplication::processEvents();
    QTabWidget* partsOrNull = editor.findChild<QTabWidget*>(QStringLiteral("renderGraphPipelineParts"));
    QLabel* writableHelpOrNull = editor.findChild<QLabel*>(QStringLiteral("renderGraphWritableResourcesHelp"));
    QLabel* shadersHelpOrNull = editor.findChild<QLabel*>(QStringLiteral("renderGraphShadersHelp"));
    REQUIRE(partsOrNull != nullptr);
    REQUIRE(writableHelpOrNull != nullptr);
    REQUIRE(shadersHelpOrNull != nullptr);
    int32 writableIndex = -1;
    for (int32 index = 0; index < partsOrNull->count(); ++index)
    {
        partsOrNull->setCurrentIndex(index);
        QApplication::processEvents();
        const QString part = partsOrNull->tabText(index);
        INFO(part.toStdString());
        CHECK(writableHelpOrNull->isVisible() == (part == QStringLiteral("Writable Resources")));
        CHECK(shadersHelpOrNull->isVisible() == (part == QStringLiteral("Shaders")));
        if (part == QStringLiteral("Writable Resources"))
        {
            writableIndex = index;
        }
    }
    REQUIRE(writableIndex >= 0);
    partsOrNull->setCurrentIndex(writableIndex);
    QApplication::processEvents();
    QTableWidget* outputsOrNull = editor.findChild<QTableWidget*>(QStringLiteral("outputs"));
    QLabel* emptyOrNull = editor.findChild<QLabel*>(QStringLiteral("renderGraphEmpty_outputs"));
    QPushButton* addOrNull = editor.findChild<QPushButton*>(QStringLiteral("renderGraphAdd_outputs"));
    QPushButton* removeOrNull = editor.findChild<QPushButton*>(QStringLiteral("renderGraphRemove_outputs"));
    REQUIRE(outputsOrNull != nullptr);
    REQUIRE(emptyOrNull != nullptr);
    REQUIRE(addOrNull != nullptr);
    REQUIRE(removeOrNull != nullptr);
    CHECK(emptyOrNull->isVisible() == true);
    CHECK(outputsOrNull->isVisible() == false);
    CHECK(removeOrNull->isEnabled() == false);
    addOrNull->click();
    CHECK(outputsOrNull->rowCount() == 1);
    CHECK(outputsOrNull->isVisible() == true);
    CHECK(emptyOrNull->isVisible() == false);
    CHECK(removeOrNull->isEnabled() == true);
    outputsOrNull->setCurrentCell(0, 0);
    removeOrNull->click();
    CHECK(emptyOrNull->isVisible() == true);
    CHECK(outputsOrNull->isVisible() == false);
}

TEST_CASE("the Shader API side panel wraps declarations at its edge", "[editor][render-graph][node-details]")
{
    QWidget host;
    QPlainTextEdit* text = new QPlainTextEdit(&host);
    QWidget* page = CreateShaderInterfaceView(text, &host);
    REQUIRE(page != nullptr);
    CHECK(text->lineWrapMode() == QPlainTextEdit::WidgetWidth);
    CHECK(text->wordWrapMode() == QTextOption::WrapAtWordBoundaryOrAnywhere);
}

namespace
{
/// A scene compute pipeline like the ComputeRayTracing sample's `primary`: two read inputs and one shader.
QJsonObject MakeSceneComputeNode()
{
    QJsonObject node = MakePipelineNode(QStringLiteral("ComputePipeline"), QStringLiteral("primary"));
    node.insert(QStringLiteral("inputs"),
                QJsonArray{QJsonObject{{QStringLiteral("id"), QStringLiteral("scene")},
                                       {QStringLiteral("type"), QStringLiteral("Scene")},
                                       {QStringLiteral("required"), true}},
                           QJsonObject{{QStringLiteral("id"), QStringLiteral("view")},
                                       {QStringLiteral("type"), QStringLiteral("View")},
                                       {QStringLiteral("required"), true}}});
    node.insert(QStringLiteral("shaders"),
                QJsonArray{QJsonObject{{QStringLiteral("id"), QStringLiteral("compute")},
                                       {QStringLiteral("stage"), QStringLiteral("compute")},
                                       {QStringLiteral("program"), QStringLiteral("Primary")}}});
    return node;
}

int32 GetColumnsWidth(const QTableWidget& table)
{
    int32 width = 0;
    for (int32 column = 0; column < table.columnCount(); ++column)
    {
        width += table.horizontalHeader()->sectionSize(column);
    }
    return width;
}
} // namespace

TEST_CASE("pipeline tables fit their columns to a narrow Properties dock instead of scrolling sideways",
          "[editor][render-graph][pipeline][node-details][layout]")
{
    constexpr int32 NARROW_DOCK_WIDTH = 240;
    constexpr int32 WIDE_DIALOG_WIDTH = 860;
    constexpr int32 HEIGHT = 900;
    QWidget dock;
    QVBoxLayout* layout = new QVBoxLayout(&dock);
    RenderGraphPipelineEditor* editor = new RenderGraphPipelineEditor(MakeSceneComputeNode(), &dock);
    editor->ShowParts();
    layout->addWidget(editor);
    QTabWidget* partsOrNull = editor->findChild<QTabWidget*>(QStringLiteral("renderGraphPipelineParts"));
    REQUIRE(partsOrNull != nullptr);
    for (const int32 width : {NARROW_DOCK_WIDTH, WIDE_DIALOG_WIDTH})
    {
        dock.resize(width, HEIGHT);
        dock.show();
        for (const QString& name : {QStringLiteral("inputs"), QStringLiteral("shaders")})
        {
            QTableWidget* tableOrNull = editor->findChild<QTableWidget*>(name);
            REQUIRE(tableOrNull != nullptr);
            partsOrNull->setCurrentWidget(tableOrNull->parentWidget());
            QApplication::processEvents();
            QApplication::processEvents();
            INFO(name.toStdString() << " at " << width << " px");
            // Row numbers are gone, and every column sits inside the table: nothing to scroll sideways to.
            CHECK(tableOrNull->verticalHeader()->isHidden() == true);
            CHECK(tableOrNull->horizontalScrollBar()->maximum() == 0);
            CHECK(GetColumnsWidth(*tableOrNull) <= tableOrNull->viewport()->width());
            CHECK(tableOrNull->mapTo(&dock, QPoint(tableOrNull->width(), 0)).x() <= dock.width());
            // The first column (a short name) keeps its whole text; only the widest columns give way.
            CHECK(tableOrNull->horizontalHeader()->sectionSize(0) >=
                  static_cast<QAbstractItemView*>(tableOrNull)->sizeHintForColumn(0));
            if (width == WIDE_DIALOG_WIDTH)
            {
                // With room to spare the columns fill the table; a text column, not a choice, takes the rest.
                CHECK(GetColumnsWidth(*tableOrNull) == tableOrNull->viewport()->width());
            }
        }
    }
    QTableWidget* inputsOrNull = editor->findChild<QTableWidget*>(QStringLiteral("inputs"));
    REQUIRE(inputsOrNull != nullptr);
    CHECK(inputsOrNull->horizontalHeaderItem(2)->text() == QStringLiteral("Required"));
    // The check box column stays narrow; the input name takes the spare width.
    CHECK(inputsOrNull->horizontalHeader()->sectionSize(2) < inputsOrNull->horizontalHeader()->sectionSize(0));
}

TEST_CASE("the Shaders part leads with one line and keeps the program and signature rules behind Learn more",
          "[editor][render-graph][pipeline][node-details]")
{
    constexpr int32 DIALOG_WIDTH = 600;
    constexpr int32 DIALOG_HEIGHT = 700;
    RenderGraphPipelineEditor editor(MakeSceneComputeNode());
    editor.resize(DIALOG_WIDTH, DIALOG_HEIGHT);
    editor.show();
    QTabWidget* partsOrNull = editor.findChild<QTabWidget*>(QStringLiteral("renderGraphPipelineParts"));
    QLabel* summaryOrNull = editor.findChild<QLabel*>(QStringLiteral("renderGraphShadersHelp"));
    QToolButton* moreOrNull = editor.findChild<QToolButton*>(QStringLiteral("renderGraphShadersLearnMore"));
    QLabel* detailsOrNull = editor.findChild<QLabel*>(QStringLiteral("renderGraphShadersDetails"));
    REQUIRE(partsOrNull != nullptr);
    REQUIRE(summaryOrNull != nullptr);
    REQUIRE(moreOrNull != nullptr);
    REQUIRE(detailsOrNull != nullptr);
    partsOrNull->setCurrentWidget(summaryOrNull->parentWidget());
    QApplication::processEvents();
    // One short sentence pair, on one line at dialog width.
    CHECK(summaryOrNull->isVisible() == true);
    CHECK(summaryOrNull->height() < 2 * summaryOrNull->fontMetrics().height());
    CHECK(summaryOrNull->text().contains(QStringLiteral("SceneContext")) == false);
    CHECK(detailsOrNull->isVisible() == false);
    CHECK(moreOrNull->isCheckable() == false);
    moreOrNull->click();
    QApplication::processEvents();
    CHECK(detailsOrNull->isVisible() == true);
    CHECK(moreOrNull->text() == QStringLiteral("Show less"));
    CHECK(detailsOrNull->text().contains(QStringLiteral("Program IDs are shared")) == true);
    CHECK(detailsOrNull->text().contains(QStringLiteral("float3 Name(SceneContext scene")) == true);
    moreOrNull->click();
    QApplication::processEvents();
    CHECK(detailsOrNull->isVisible() == false);
    CHECK(moreOrNull->text() == QStringLiteral("Learn more"));
}

TEST_CASE("the parts frame is as tall as the part on show", "[editor][render-graph][pipeline][node-details][layout]")
{
    QJsonObject node = MakeSceneComputeNode();
    node.insert(QStringLiteral("outputs"), QJsonArray{});
    constexpr int32 DIALOG_WIDTH = 600;
    constexpr int32 DIALOG_HEIGHT = 900;
    // Like the Details form: the editor gets its own height, and any spare height falls below it.
    QWidget form;
    QVBoxLayout* layout = new QVBoxLayout(&form);
    RenderGraphPipelineEditor* editor = new RenderGraphPipelineEditor(node, &form);
    layout->addWidget(editor);
    layout->addStretch(1);
    form.resize(DIALOG_WIDTH, DIALOG_HEIGHT);
    form.show();
    QTabWidget* partsOrNull = editor->findChild<QTabWidget*>(QStringLiteral("renderGraphPipelineParts"));
    QLabel* emptyOrNull = editor->findChild<QLabel*>(QStringLiteral("renderGraphEmpty_outputs"));
    QTableWidget* inputsOrNull = editor->findChild<QTableWidget*>(QStringLiteral("inputs"));
    REQUIRE(partsOrNull != nullptr);
    REQUIRE(emptyOrNull != nullptr);
    REQUIRE(inputsOrNull != nullptr);
    partsOrNull->setCurrentWidget(emptyOrNull->parentWidget());
    QApplication::processEvents();
    const int32 emptyPart = partsOrNull->sizeHint().height();
    partsOrNull->setCurrentWidget(inputsOrNull->parentWidget());
    QApplication::processEvents();
    const int32 tablePart = partsOrNull->sizeHint().height();
    // A one-line empty part is shorter than a two-row table; neither takes the tallest part's height.
    CHECK(emptyPart < tablePart);
    CHECK(partsOrNull->currentWidget()->height() <=
          partsOrNull->currentWidget()->sizeHint().height() + partsOrNull->fontMetrics().height());
}

TEST_CASE("shader part tooltips stay off the Shaders help", "[editor][render-graph][pipeline][node-details]")
{
    QJsonObject node = MakeSceneComputeNode();
    QJsonArray shaders = node.value(QStringLiteral("shaders")).toArray();
    shaders.append(QJsonObject{{QStringLiteral("id"), QStringLiteral("trace")},
                               {QStringLiteral("stage"), QStringLiteral("compute")},
                               {QStringLiteral("program"), QStringLiteral("Shader_scenecomputepipeline_trace_long")}});
    node.insert(QStringLiteral("shaders"), shaders);
    RenderGraphPipelineEditor editor(node);
    constexpr int32 DIALOG_WIDTH = 900;
    constexpr int32 DIALOG_HEIGHT = 700;
    editor.ShowParts();
    editor.resize(DIALOG_WIDTH, DIALOG_HEIGHT);
    editor.show();
    QApplication::processEvents();
    // A part button's label says what it does; it has no tooltip to cover the help under it.
    for (QToolButton* part : editor.findChildren<QToolButton*>())
    {
        if (part->objectName().startsWith(QStringLiteral("renderGraphPart_")) == true)
        {
            INFO(part->text().toStdString());
            CHECK(part->toolTip().isEmpty() == true);
        }
    }
    QToolButton* shortChipOrNull = editor.findChild<QToolButton*>(QStringLiteral("renderGraphShaderPart_compute"));
    QToolButton* longChipOrNull = editor.findChild<QToolButton*>(QStringLiteral("renderGraphShaderPart_trace"));
    REQUIRE(shortChipOrNull != nullptr);
    REQUIRE(longChipOrNull != nullptr);
    // A chip that shows its whole name needs no tooltip; an elided one carries the full name.
    const QChar ellipsis(0x2026);
    CHECK(shortChipOrNull->toolTip().isEmpty() == (shortChipOrNull->text().contains(ellipsis) == false));
    CHECK(longChipOrNull->text().contains(ellipsis) == true);
    CHECK(longChipOrNull->toolTip().contains(QStringLiteral("Shader_scenecomputepipeline_trace_long")) == true);
    const QPoint centre = longChipOrNull->rect().center();
    QHelpEvent help(QEvent::ToolTip, centre, longChipOrNull->mapToGlobal(centre));
    QApplication::sendEvent(longChipOrNull, &help);
    QApplication::processEvents();
    QWidget* tipOrNull = nullptr;
    for (QWidget* top : QApplication::topLevelWidgets())
    {
        if (QString::fromLatin1(top->metaObject()->className()) == QStringLiteral("QTipLabel") &&
            top->isVisible() == true)
        {
            tipOrNull = top;
        }
    }
    REQUIRE(tipOrNull != nullptr);
    // It opens on the chip's own row, not under the pointer where the help starts.
    const int32 chipBottom = longChipOrNull->mapToGlobal(QPoint(0, longChipOrNull->height())).y();
    CHECK(tipOrNull->geometry().top() < chipBottom);
    CHECK(tipOrNull->geometry().top() >= longChipOrNull->mapToGlobal(QPoint(0, 0)).y() - 1);
    QToolTip::hideText();
}
