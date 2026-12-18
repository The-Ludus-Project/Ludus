#include "filesystem_fixture.h"
#include "internal/render_graph_template_registry.h"
#include "render_graph_template_fixture.h"

// Built-in creation and canvas settings use the real shared backend and document history.
#include "internal/controller.h"
#include "internal/render_graph_build_limits.h"
#include "internal/render_graph_canvas.h"
#include "internal/render_graph_configuration_template.h"
#include "internal/render_graph_document.h"
#include "internal/render_graph_luminaire_coverage.h"
#include "internal/render_graph_pipeline_node.h"
#include "internal/render_graph_quick_add.h"
#include "internal/render_graph_shader_language.h"
#include "internal/renderer_workspace.h"
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
#    include "internal/reference_capture_window.h"
#    include "internal/render_graph_library_capture.h"
#endif

#include <ludus/foundation/base/types.h>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <QAbstractButton>
#include <QAction>
#include <QApplication>
#include <QComboBox>
#include <QContextMenuEvent>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QDirIterator>
#include <QDoubleSpinBox>
#include <QFile>
#include <QFileInfo>
#include <QGraphicsScene>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QPushButton>
#include <QScrollArea>
#include <QSignalSpy>
#include <QSpinBox>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>

using namespace ludus::editor;
using namespace ludus::foundation;
namespace
{
constexpr int32 TEMPLATE_JOB_TIMEOUT_MILLISECONDS = 60000;
constexpr int32 TEMPLATE_WORKSPACE_WIDTH = 1280;
constexpr int32 TEMPLATE_WORKSPACE_HEIGHT = 800;
constexpr int32 TEMPLATE_PROPERTIES_WIDTH = 320;
constexpr int32 TEMPLATE_PROPERTIES_HEIGHT = 700;
const QString ROOT_GRAPH = QStringLiteral("main.lurender.json");
QString FindTemplatePython()
{
    return QString::fromUtf8(LUDUS_TEST_PYTHON);
}

void RequirePickerProfile(const QString& identity)
{
#if defined(Q_OS_WIN)
    // The native New Graph picker targets DXIL. These positive picker tests
    // require an admitted Metal or Vulkan target; the Windows rejection has
    // separate coverage below. Source-only configuration imports still run.
    for (const RenderGraphTemplate& entry :
         RenderGraphTemplateRegistry::GetBuiltIn().GetTemplates(RenderGraphTemplateKind::Graph))
    {
        if (entry.Identity == identity && (entry.Requirements.contains(QStringLiteral("native-ray-tracing")) == true ||
                                           entry.Requirements.contains(QStringLiteral("compute-ray-tracing")) == true))
        {
            SKIP("This template requires a Metal or Vulkan package; the Windows picker targets DXIL.");
        }
    }
#else
    static_cast<void>(identity);
#endif
}

QPoint PrepareBlankCanvasPoint(RenderGraphCanvas& inoutCanvas)
{
    constexpr float64 EMPTY_MARGIN_SCENE = 100;
    const QPointF paddingScene(EMPTY_MARGIN_SCENE, EMPTY_MARGIN_SCENE);
    const QPointF blankScene = inoutCanvas.scene()->itemsBoundingRect().bottomRight() + paddingScene;
    inoutCanvas.setSceneRect(
        inoutCanvas.sceneRect().united(QRectF(blankScene - paddingScene, blankScene + paddingScene)));
    inoutCanvas.centerOn(blankScene);
    const QPoint positionViewport = inoutCanvas.mapFromScene(blankScene);
    REQUIRE(inoutCanvas.viewport()->rect().contains(positionViewport) == true);
    REQUIRE(inoutCanvas.itemAt(positionViewport) == nullptr);
    return positionViewport;
}

void CustomizeTemplateBase(RendererWorkspace& inoutWorkspace)
{
    tests::SetTemplateAuthoringProfiles(inoutWorkspace.GetDocument());
    REQUIRE(inoutWorkspace.CustomizeBuiltIn() == true);
#if defined(Q_OS_WIN)
    const QString package = inoutWorkspace.GetDocument().GetPackageRoot();
    REQUIRE(inoutWorkspace.OpenGraph(QDir(package).filePath(ROOT_GRAPH)) == true);
#endif
}
} // namespace

#if defined(Q_OS_WIN)
TEST_CASE("DXIL graph creation refuses a Metal or Vulkan ray template without publishing files",
          "[editor][render-graph][windows][template]")
{
    QTemporaryDir project;
    REQUIRE(project.isValid() == true);
    RendererWorkspace workspace({FindTemplatePython(), {}, QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT)});
    workspace.SetProject(project.path(), 1);
    const QByteArray original = workspace.GetDocument().GetDraft(ROOT_GRAPH);
    QSignalSpy finished(&workspace, &RendererWorkspace::JobFinished);
    REQUIRE(workspace.CreateGraph(QStringLiteral("Unsupported"), QStringLiteral("restir-di")) == true);
    REQUIRE((finished.isEmpty() == false || finished.wait(TEMPLATE_JOB_TIMEOUT_MILLISECONDS) == true));
    const QString status = workspace.GetStatusText();
    INFO(status.toStdString());
    CHECK(status.contains(QStringLiteral("select Metal or Vulkan")) == true);
    CHECK(workspace.GetDocument().GetDraft(ROOT_GRAPH) == original);
    CHECK(QFileInfo::exists(project.filePath(QStringLiteral("graphs/Unsupported"))) == false);
}
#endif

TEST_CASE("ReSTIR template settings are editable from the canvas with Properties hidden",
          "[editor][render-graph][restir-template]")
{
    RequirePickerProfile(QStringLiteral("restir-di"));
    QTemporaryDir project;
    REQUIRE(project.isValid() == true);
    QWidget properties;
    RendererWorkspace workspace({FindTemplatePython(), {}, QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT)});
    workspace.SetProject(project.path(), 1);
    workspace.resize(TEMPLATE_WORKSPACE_WIDTH, TEMPLATE_WORKSPACE_HEIGHT);
    QWidget* inspector = workspace.TakeInspectorPanel(&properties);
    inspector->hide();
    properties.hide();
    workspace.show();
    QSignalSpy finished(&workspace, &RendererWorkspace::JobFinished);
    QTimer::singleShot(0, &workspace, []() {
        QDialog* dialogOrNull = qobject_cast<QDialog*>(QApplication::activeModalWidget());
        REQUIRE(dialogOrNull != nullptr);
        QComboBox* templateOrNull = dialogOrNull->findChild<QComboBox*>(QStringLiteral("newRenderGraphTemplate"));
        REQUIRE(templateOrNull != nullptr);
        templateOrNull->setCurrentIndex(templateOrNull->findData(QStringLiteral("restir-di")));
        const QString capture = qEnvironmentVariable("LUDUS_EDITOR_RESTIR_CAPTURE");
        if (capture.isEmpty() == false)
        {
            REQUIRE(dialogOrNull->grab().save(capture + QStringLiteral("-template.png")) == true);
        }
        dialogOrNull->accept();
    });
    REQUIRE(workspace.PromptNewGraph() == true);
    REQUIRE(finished.wait(TEMPLATE_JOB_TIMEOUT_MILLISECONDS) == true);
    INFO(workspace.GetStatusText().toStdString());
    REQUIRE(workspace.GetDocument().GetDraft(QStringLiteral("library.lurender.json")).contains("bytes_per_pixel") ==
            true);
    const QString manifest = QStringLiteral("main.lushader.json");
    const QByteArray original = workspace.GetDocument().GetDraft(manifest);
    REQUIRE(original.contains("RESTIR_INITIAL_CANDIDATE_COUNT") == true);
    REQUIRE(workspace.GetCanvas().GetNodeCount() > 0);
    CHECK(inspector->isVisible() == false);
    const auto getCount = [&workspace, &manifest]() {
        return QJsonDocument::fromJson(workspace.GetDocument().GetDraft(manifest))
            .object()
            .value(QStringLiteral("settings"))
            .toArray()[0]
            .toObject()
            .value(QStringLiteral("value"))
            .toInt();
    };
    CHECK(getCount() == 8);
    bool hasOpenedSettings = false;
    QTimer::singleShot(0, &workspace, [&workspace, &hasOpenedSettings]() {
        QMenu* menuOrNull = qobject_cast<QMenu*>(QApplication::activePopupWidget());
        REQUIRE(menuOrNull != nullptr);
        QAction* settingsOrNull = menuOrNull->findChild<QAction*>(QStringLiteral("renderGraphEditSettingsAction"));
        REQUIRE(settingsOrNull != nullptr);
        REQUIRE(settingsOrNull->isEnabled() == true);
        menuOrNull->close();
        QTimer::singleShot(0, &workspace, [&hasOpenedSettings]() {
            QDialog* dialogOrNull = qobject_cast<QDialog*>(QApplication::activeModalWidget());
            REQUIRE(dialogOrNull != nullptr);
            QSpinBox* candidatesOrNull =
                dialogOrNull->findChild<QSpinBox*>(QStringLiteral("renderGraphSetting_RESTIR_INITIAL_CANDIDATE_COUNT"));
            REQUIRE(candidatesOrNull != nullptr);
            candidatesOrNull->setFocus();
            candidatesOrNull->selectAll();
            QTest::keyClicks(candidatesOrNull, QStringLiteral("12"));
            QSignalSpy committed(candidatesOrNull, &QSpinBox::editingFinished);
            QTest::keyClick(candidatesOrNull, Qt::Key_Return);
            CHECK(committed.count() > 0);
            hasOpenedSettings = true;
            const QString capture = qEnvironmentVariable("LUDUS_EDITOR_RESTIR_CAPTURE");
            if (capture.isEmpty() == false)
            {
                REQUIRE(dialogOrNull->grab().save(capture + QStringLiteral("-settings.png")) == true);
            }
            dialogOrNull->reject();
        });
        settingsOrNull->trigger();
    });
    RenderGraphCanvas& canvas = workspace.GetCanvas();
    const QPoint position = PrepareBlankCanvasPoint(canvas);
    QContextMenuEvent context(QContextMenuEvent::Mouse, position, canvas.viewport()->mapToGlobal(position));
    QCoreApplication::sendEvent(canvas.viewport(), &context);
    REQUIRE(hasOpenedSettings == true);
    CHECK(getCount() == 12);
    CHECK(workspace.GetDocument().GetSaved(manifest) == original);
    REQUIRE(workspace.CanUndo() == true);
    workspace.Undo();
    CHECK(getCount() == 8);
    workspace.Redo();
    CHECK(getCount() == 12);
    REQUIRE(workspace.Save() == true);
    REQUIRE(workspace.Validate() == true);
    REQUIRE(finished.wait(TEMPLATE_JOB_TIMEOUT_MILLISECONDS) == true);
    INFO(workspace.GetLastResult().Message.toStdString());
    CHECK(workspace.GetLastResult().IsSuccessful == true);
    const QString path = QDir(project.path()).filePath(QStringLiteral("graphs/Main/main.lurender.json"));
    RenderGraphDocument reloaded;
    REQUIRE(reloaded.Load(QFileInfo(path).absolutePath(), ROOT_GRAPH) == RenderGraphDocumentStatus::Ok);
    CHECK(reloaded.GetDraft(manifest) == workspace.GetDocument().GetSaved(manifest));
}

TEST_CASE("Visibility templates are created from the editor picker with Properties hidden",
          "[editor][render-graph][visibility-template]")
{
    QString identity;
    SECTION("visibility buffer and depth")
    {
        identity = QStringLiteral("visibility-buffer");
    }
    SECTION("barebones secondary rays")
    {
        identity = QStringLiteral("secondary-ray-starter");
    }
    SECTION("surface reconstruction and secondary rays")
    {
        identity = QStringLiteral("visibility-secondary-rays");
    }
    SECTION("tiled emitter tables and MIS direct lighting")
    {
        identity = QStringLiteral("tiled-vbuffer-nee");
    }
    RequirePickerProfile(identity);
    QTemporaryDir project;
    REQUIRE(project.isValid() == true);
    QWidget properties;
    RendererWorkspace workspace({FindTemplatePython(), {}, QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT)});
    workspace.SetProject(project.path(), 1);
    QWidget* inspector = workspace.TakeInspectorPanel(&properties);
    inspector->hide();
    properties.hide();
    workspace.show();
    QSignalSpy finished(&workspace, &RendererWorkspace::JobFinished);
    QTimer::singleShot(0, &workspace, [&identity]() {
        QDialog* dialogOrNull = qobject_cast<QDialog*>(QApplication::activeModalWidget());
        REQUIRE(dialogOrNull != nullptr);
        QComboBox* templateOrNull = dialogOrNull->findChild<QComboBox*>(QStringLiteral("newRenderGraphTemplate"));
        REQUIRE(templateOrNull != nullptr);
        const int32 selected = templateOrNull->findData(identity);
        REQUIRE(selected >= 0);
        templateOrNull->setCurrentIndex(selected);
        CHECK(templateOrNull->currentData(Qt::ToolTipRole).toString().isEmpty() == false);
        dialogOrNull->accept();
    });
    REQUIRE(workspace.PromptNewGraph() == true);
    REQUIRE(finished.wait(TEMPLATE_JOB_TIMEOUT_MILLISECONDS) == true);
    INFO(workspace.GetStatusText().toStdString());
    REQUIRE(workspace.GetCanvas().GetNodeCount() > 0);
    CHECK(inspector->isVisible() == false);
    const QByteArray manifest = workspace.GetDocument().GetDraft(QStringLiteral("main.lushader.json"));
    CHECK(manifest.contains("Flat") == true);
    const bool hasRays = identity != QStringLiteral("visibility-buffer");
    CHECK(manifest.contains("visibility_buffer") == hasRays);
    const QByteArray graph = workspace.GetDocument().GetDraft(QStringLiteral("library.lurender.json"));
    CHECK(graph.contains("GraphicsPipeline") == true);
    const QByteArray rayLibrary =
        identity == QStringLiteral("secondary-ray-starter")
            ? workspace.GetDocument().GetDraft(QStringLiteral("starter_library.lurender.json"))
            : graph;
    CHECK(rayLibrary.contains("RayTracingPipeline") == hasRays);
    if (identity == QStringLiteral("tiled-vbuffer-nee"))
    {
        CHECK(graph.contains("bytes_per_pixel") == true);
        CHECK(workspace.GetDocument().GetDraft(QStringLiteral("main_shaders/tile_table.luslh")).isEmpty() == false);
    }
    CHECK(graph.contains("visibility") == true);
    CHECK(graph.contains("depth") == true);
    REQUIRE(workspace.Validate() == true);
    REQUIRE(finished.wait(TEMPLATE_JOB_TIMEOUT_MILLISECONDS) == true);
    INFO(workspace.GetLastResult().Message.toStdString());
    CHECK(workspace.GetLastResult().IsSuccessful == true);
}

TEST_CASE("ReSTIR configuration template fills an existing graph library from the canvas",
          "[editor][render-graph][restir-library]")
{
    QTemporaryDir project;
    QWidget properties;
    RendererWorkspace workspace({FindTemplatePython(), {}, QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT)});
    workspace.SetProject(project.path(), 1);
    workspace.SetLivePreview(false);
    workspace.resize(TEMPLATE_WORKSPACE_WIDTH, TEMPLATE_WORKSPACE_HEIGHT);
    QWidget* inspector = workspace.TakeInspectorPanel(&properties);
    inspector->hide();
    properties.hide();
    workspace.show();
    CustomizeTemplateBase(workspace);
    REQUIRE(workspace.IsBuiltIn() == false);
    REQUIRE(QFileInfo::exists(QDir(workspace.GetDocument().GetPackageRoot()).filePath(ROOT_GRAPH)) == true);
    REQUIRE(workspace.CreateSubgraph(QStringLiteral("raytracing")) == true);
    REQUIRE(workspace.CreateConfiguration(QStringLiteral("RestirDi")) == true);
    RenderGraphDocument& document = workspace.GetDocument();
    const QString library = QStringLiteral("raytracing.lurender.json");
    const QString manifest = QStringLiteral("main.lushader.json");
    const QByteArray beforeLibrary = document.GetDraft(library);
    const QByteArray beforeManifest = document.GetDraft(manifest);
    const QByteArray beforeRaster = document.GetDraft(QStringLiteral("rasterize.lurender.json"));
    bool hasAppliedTemplate = false;
    QTimer::singleShot(0, &workspace, [&workspace, &hasAppliedTemplate]() {
        QMenu* menuOrNull = qobject_cast<QMenu*>(QApplication::activePopupWidget());
        REQUIRE(menuOrNull != nullptr);
        QAction* actionOrNull =
            menuOrNull->findChild<QAction*>(QStringLiteral("renderGraphApplyConfigurationTemplate"));
        REQUIRE(actionOrNull != nullptr);
        REQUIRE(actionOrNull->isEnabled() == true);
        menuOrNull->close();
        QTimer::singleShot(0, &workspace, [&hasAppliedTemplate]() {
            QDialog* dialogOrNull = qobject_cast<QDialog*>(QApplication::activeModalWidget());
            REQUIRE(dialogOrNull != nullptr);
            QLineEdit* nameOrNull =
                dialogOrNull->findChild<QLineEdit*>(QStringLiteral("renderGraphTemplateConfiguration"));
            REQUIRE(nameOrNull != nullptr);
            CHECK(nameOrNull->text() == QStringLiteral("RestirDi"));
            QDialogButtonBox* buttonsOrNull = dialogOrNull->findChild<QDialogButtonBox*>();
            REQUIRE(buttonsOrNull != nullptr);
            const QString capture = qEnvironmentVariable("LUDUS_EDITOR_RESTIR_LIBRARY_CAPTURE");
            if (capture.isEmpty() == false)
            {
                REQUIRE(dialogOrNull->grab().save(capture + QStringLiteral("-dialog.png")) == true);
            }
            buttonsOrNull->button(QDialogButtonBox::Apply)->click();
            hasAppliedTemplate = true;
        });
        actionOrNull->trigger();
    });
    RenderGraphCanvas& canvas = workspace.GetCanvas();
    const QPoint position = PrepareBlankCanvasPoint(canvas);
    QContextMenuEvent event(QContextMenuEvent::Mouse, position, canvas.viewport()->mapToGlobal(position));
    QApplication::sendEvent(canvas.viewport(), &event);
    REQUIRE(hasAppliedTemplate == true);
    CHECK(inspector->isVisible() == false);
    CHECK(canvas.GetConfiguration() == QStringLiteral("RestirDi"));
    CHECK(canvas.GetNodeCount() == 6);
    CHECK(document.GetDraft(library).contains("input.scene") == true);
    CHECK(document.GetDraft(library).contains("bytes_per_pixel") == true);
    CHECK(document.GetDraft(manifest).contains("RestirInitialClosest") == true);
    CHECK(document.GetDraft(QStringLiteral("restir_di/main_shaders/initial.lusl")).isEmpty() == false);
    CHECK(document.GetDraft(QStringLiteral("rasterize.lurender.json")) == beforeRaster);
    CHECK(QFileInfo::exists(
              QDir(document.GetPackageRoot()).filePath(QStringLiteral("restir_di/main_shaders/initial.lusl"))) ==
          false);
    const QByteArray afterLibrary = document.GetDraft(library);
    const QByteArray afterManifest = document.GetDraft(manifest);
    workspace.Undo();
    CHECK(document.GetDraft(library) == beforeLibrary);
    CHECK(document.GetDraft(manifest) == beforeManifest);
    CHECK(document.GetDraft(QStringLiteral("restir_di/main_shaders/initial.lusl")).isEmpty() == true);
    workspace.Redo();
    CHECK(document.GetDraft(library) == afterLibrary);
    CHECK(document.GetDraft(manifest) == afterManifest);
    CHECK(workspace.ApplyRestirTemplate(QStringLiteral("RestirDi")) == false);
    CHECK(document.GetDraft(library) == afterLibrary);
    CHECK(document.GetDraft(manifest) == afterManifest);
    const QString capture = qEnvironmentVariable("LUDUS_EDITOR_RESTIR_LIBRARY_CAPTURE");
    if (capture.isEmpty() == false)
    {
        REQUIRE(workspace.grab().save(capture + QStringLiteral("-canvas.png")) == true);
    }
    // Select the reusable configuration in the parent's existing Subgraph node.
    QJsonObject root;
    REQUIRE(document.GetGraph(ROOT_GRAPH, root) == true);
    QJsonArray configurations = root.value(QStringLiteral("configurations")).toArray();
    QJsonObject parent = configurations.first().toObject();
    QJsonArray nodes;
    for (const QJsonValueConstRef value : parent.value(QStringLiteral("nodes")).toArray())
    {
        QJsonObject node = value.toObject();
        if (node.value(QStringLiteral("kind")).toString() == QStringLiteral("Subgraph"))
        {
            if (node.value(QStringLiteral("id")).toString() != QStringLiteral("raster"))
            {
                continue;
            }
            node.insert(QStringLiteral("asset"), library);
            node.insert(QStringLiteral("configuration"), QStringLiteral("RestirDi"));
        }
        nodes.append(node);
    }
    QJsonArray edges;
    for (const QJsonValueConstRef value : parent.value(QStringLiteral("edges")).toArray())
    {
        // The ray libraries declare no optional Baked Lighting input, which the engine default connects.
        const QString destination = value.toObject().value(QStringLiteral("to")).toString();
        if (destination != QStringLiteral("raster.depth") && destination != QStringLiteral("raster.bakedLighting"))
        {
            edges.append(value);
        }
    }
    parent.insert(QStringLiteral("nodes"), nodes);
    parent.insert(QStringLiteral("edges"), edges);
    configurations.replace(0, parent);
    root.insert(QStringLiteral("configurations"), configurations);
    REQUIRE(document.SetText(ROOT_GRAPH, EncodeCanonicalJson(root)) == RenderGraphDocumentStatus::Ok);
    const QJsonArray importedPrograms =
        QJsonDocument::fromJson(document.GetDraft(manifest)).object().value(QStringLiteral("programs")).toArray();
    for (const QJsonValueConstRef value : importedPrograms)
    {
        const QString source = value.toObject().value(QStringLiteral("source")).toString();
        INFO(source.toStdString());
        REQUIRE(document.GetDraft(source).isEmpty() == false);
    }
    QTemporaryDir unsavedSnapshot;
    REQUIRE(document.WriteSnapshot(unsavedSnapshot.path()) == RenderGraphDocumentStatus::Ok);
    for (const QJsonValueConstRef value : importedPrograms)
    {
        CHECK(QFileInfo::exists(
                  QDir(unsavedSnapshot.path()).filePath(value.toObject().value(QStringLiteral("source")).toString())) ==
              true);
    }
    const QString helper = qEnvironmentVariable("LUDUS_RESTIR_TEST_HELPER");
    const QString compiler = qEnvironmentVariable("LUDUS_RESTIR_TEST_COMPILER");
    if (helper.isEmpty() == false && compiler.isEmpty() == false)
    {
        RenderGraphBuildSettings settings;
        settings.ShouldOverrideTools = true;
        settings.Tools.Helper = helper;
        settings.Tools.Compiler = compiler;
        settings.Tools.SpirvCross = qEnvironmentVariable("LUDUS_RESTIR_TEST_TRANSLATOR");
        workspace.SetBuildSettings(settings);
        QSignalSpy built(&workspace, &RendererWorkspace::JobFinished);
        REQUIRE(workspace.Build() == true);
        REQUIRE(built.wait(TEMPLATE_JOB_TIMEOUT_MILLISECONDS) == true);
        INFO(workspace.GetLastResult().Message.toStdString());
        CHECK(workspace.GetLastResult().IsSuccessful == true);
        CHECK(document.GetSaved(manifest) == beforeManifest);
        CHECK(QFileInfo::exists(
                  QDir(document.GetPackageRoot()).filePath(QStringLiteral("restir_di/main_shaders/miss.lusl"))) ==
              false);
    }
    REQUIRE(workspace.Save() == true);
    QSignalSpy finished(&workspace, &RendererWorkspace::JobFinished);
    REQUIRE(workspace.Validate() == true);
    REQUIRE(finished.wait(TEMPLATE_JOB_TIMEOUT_MILLISECONDS) == true);
    INFO(workspace.GetLastResult().Message.toStdString());
    CHECK(workspace.GetLastResult().IsSuccessful == true);
    RenderGraphDocument reloaded;
    REQUIRE(reloaded.Load(document.GetPackageRoot(), ROOT_GRAPH) == RenderGraphDocumentStatus::Ok);
    CHECK(reloaded.GetDraft(library) == afterLibrary);
    for (const QString& file : document.GetFiles())
    {
        INFO(file.toStdString());
        CHECK(reloaded.GetDraft(file) == document.GetDraft(file));
    }
    if (helper.isEmpty() == false && compiler.isEmpty() == false)
    {
        RendererWorkspace reopened({FindTemplatePython(), {}, QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT)});
        reopened.SetProject(project.path(), 2);
        reopened.SetLivePreview(false);
        REQUIRE(reopened.IsBuiltIn() == false);
        RenderGraphBuildSettings settings;
        settings.ShouldOverrideTools = true;
        settings.Tools.Helper = helper;
        settings.Tools.Compiler = compiler;
        settings.Tools.SpirvCross = qEnvironmentVariable("LUDUS_RESTIR_TEST_TRANSLATOR");
        reopened.SetBuildSettings(settings);
        QSignalSpy built(&reopened, &RendererWorkspace::JobFinished);
        REQUIRE(reopened.Build() == true);
        REQUIRE(built.wait(TEMPLATE_JOB_TIMEOUT_MILLISECONDS) == true);
        INFO(reopened.GetLastResult().Message.toStdString());
        CHECK(reopened.GetLastResult().IsSuccessful == true);
    }
    const QString fixture = qEnvironmentVariable("LUDUS_RESTIR_LIBRARY_FIXTURE");
    if (fixture.isEmpty() == false)
    {
        REQUIRE(document.WriteSnapshot(fixture) == RenderGraphDocumentStatus::Ok);
    }
}

TEST_CASE("Root canvas inserts a ReSTIR subgraph transactionally and rejects conflicting budgets",
          "[editor][render-graph][restir-library]")
{
    QTemporaryDir project;
    RendererWorkspace workspace({});
    workspace.SetProject(project.path(), 1);
    tests::SetTemplateAuthoringProfiles(workspace.GetDocument());
    workspace.SetLivePreview(false);
    RenderGraphDocument& document = workspace.GetDocument();
    const QByteArray beforeRoot = document.GetDraft(ROOT_GRAPH);
    const QByteArray beforeManifest = document.GetDraft(QStringLiteral("main.lushader.json"));
    REQUIRE(workspace.ApplyRestirTemplate(QStringLiteral("Lighting")) == true);
    CHECK(document.GetDraft(ROOT_GRAPH).contains("Lighting.lurender.json") == true);
    CHECK(document.GetDraft(QStringLiteral("Lighting.lurender.json")).contains("RestirInitialClosest") == true);
    CHECK(workspace.GetCanvas().GetFile() == QStringLiteral("Lighting.lurender.json"));
    workspace.Undo();
    CHECK(document.GetDraft(ROOT_GRAPH) == beforeRoot);
    CHECK(document.GetDraft(QStringLiteral("main.lushader.json")) == beforeManifest);
    CHECK(document.GetDraft(QStringLiteral("Lighting.lurender.json")).isEmpty() == true);
    workspace.Redo();
    CHECK(document.GetDraft(QStringLiteral("Lighting.lurender.json")).isEmpty() == false);
    workspace.Undo();
    QJsonObject manifest = QJsonDocument::fromJson(beforeManifest).object();
    QJsonObject budgets = manifest.value(QStringLiteral("budgets")).toObject();
    budgets.insert(QStringLiteral("programs"), 1);
    manifest.insert(QStringLiteral("budgets"), budgets);
    REQUIRE(document.SetText(QStringLiteral("main.lushader.json"), EncodeCanonicalJson(manifest)) ==
            RenderGraphDocumentStatus::Ok);
    const QByteArray constrained = document.GetDraft(QStringLiteral("main.lushader.json"));
    QString error;
    CHECK(document.ApplyRestirTemplate(ROOT_GRAPH, QStringLiteral("Lighting"), error) ==
          RenderGraphDocumentStatus::Capacity);
    CHECK(error.contains(QStringLiteral("needs 9 shader programs")) == true);
    CHECK(error.contains(QStringLiteral("budgets.programs is 1")) == true);
    CHECK(document.GetDraft(ROOT_GRAPH) == beforeRoot);
    CHECK(document.GetDraft(QStringLiteral("main.lushader.json")) == constrained);
    CHECK(document.GetDraft(QStringLiteral("Lighting.lurender.json")).isEmpty() == true);
}

TEST_CASE("ReSTIR import upgrades default budgets beside an existing ray pipeline",
          "[editor][render-graph][restir-library]")
{
    QTemporaryDir project;
    RendererWorkspace workspace({});
    workspace.SetProject(project.path(), 1);
    tests::SetTemplateAuthoringProfiles(workspace.GetDocument());
    workspace.SetLivePreview(false);
    RenderGraphDocument& document = workspace.GetDocument();
    const QString configuration = QStringLiteral("Default");
    QJsonObject pipeline = MakePipelineNode(QStringLiteral("RayTracingPipeline"), QStringLiteral("trace"));
    REQUIRE(document.AddNode(ROOT_GRAPH, configuration, pipeline) == RenderGraphDocumentStatus::Ok);
    QJsonArray shaders;
    for (const QString& stage :
         {QStringLiteral("ray_generation"), QStringLiteral("miss"), QStringLiteral("closest_hit")})
    {
        shaders.append(QJsonObject{{QStringLiteral("id"), stage},
                                   {QStringLiteral("stage"), stage},
                                   {QStringLiteral("program"), QStringLiteral("Program")}});
    }
    pipeline.insert(QStringLiteral("shaders"), shaders);
    REQUIRE(document.ApplyPipeline(ROOT_GRAPH, configuration, pipeline) == RenderGraphDocumentStatus::Ok);
    const QString manifestFile = QStringLiteral("main.lushader.json");
    const QByteArray beforeRoot = document.GetDraft(ROOT_GRAPH);
    const QByteArray beforeManifest = document.GetDraft(manifestFile);
    const QJsonObject before = QJsonDocument::fromJson(beforeManifest).object();
    const QJsonArray previousPrograms = before.value(QStringLiteral("programs")).toArray();
    CHECK(previousPrograms.size() == 7);
    QString error;
    REQUIRE(document.ApplyRestirTemplate(ROOT_GRAPH, QStringLiteral("Lighting"), error) ==
            RenderGraphDocumentStatus::Ok);
    CHECK(error.isEmpty() == true);
    const QByteArray afterManifest = document.GetDraft(manifestFile);
    const QJsonObject after = QJsonDocument::fromJson(afterManifest).object();
    CHECK(after.value(QStringLiteral("programs")).toArray().size() == 12);
    CHECK(after.value(QStringLiteral("budgets")).toObject().value(QStringLiteral("programs")).toInt() == 16);
    CHECK(after.value(QStringLiteral("budgets")).toObject().contains(QStringLiteral("artifacts")) == false);
    for (const QJsonValueConstRef program : previousPrograms)
    {
        CHECK(after.value(QStringLiteral("programs")).toArray().contains(program) == true);
    }
    workspace.Undo();
    CHECK(document.GetDraft(ROOT_GRAPH) == beforeRoot);
    CHECK(document.GetDraft(manifestFile) == beforeManifest);
    CHECK(document.GetDraft(QStringLiteral("Lighting.lurender.json")).isEmpty() == true);
    workspace.Redo();
    CHECK(document.GetDraft(manifestFile) == afterManifest);
}

TEST_CASE("ReSTIR import preserves custom admission budgets and drops derived legacy fields",
          "[editor][render-graph][restir-library]")
{
    QTemporaryDir project;
    RendererWorkspace workspace({});
    workspace.SetProject(project.path(), 1);
    tests::SetTemplateAuthoringProfiles(workspace.GetDocument());
    workspace.SetLivePreview(false);
    RenderGraphDocument& document = workspace.GetDocument();
    const QString manifestFile = QStringLiteral("main.lushader.json");
    QJsonObject manifest = QJsonDocument::fromJson(document.GetDraft(manifestFile)).object();
    const QJsonObject budgets{{QStringLiteral("configurations"), 4},
                              {QStringLiteral("programs"), 24},
                              {QStringLiteral("artifacts"), 96},
                              {QStringLiteral("pipelines"), 32}};
    manifest.insert(QStringLiteral("budgets"), budgets);
    REQUIRE(document.SetText(manifestFile, EncodeCanonicalJson(manifest)) == RenderGraphDocumentStatus::Ok);
    QString error;
    REQUIRE(document.ApplyRestirTemplate(ROOT_GRAPH, QStringLiteral("Lighting"), error) ==
            RenderGraphDocumentStatus::Ok);
    const QJsonObject authored{{QStringLiteral("configurations"), 4}, {QStringLiteral("programs"), 24}};
    CHECK(QJsonDocument::fromJson(document.GetDraft(manifestFile)).object().value(QStringLiteral("budgets")) ==
          authored);
}

TEST_CASE("ReSTIR import keeps conflicting authored inputs and uses numbered names instead",
          "[editor][render-graph][restir-library][template-instance]")
{
    QTemporaryDir project;
    RendererWorkspace workspace({});
    workspace.SetProject(project.path(), 1);
    tests::SetTemplateAuthoringProfiles(workspace.GetDocument());
    workspace.SetLivePreview(false);
    RenderGraphDocument& document = workspace.GetDocument();
    const QString manifestFile = QStringLiteral("main.lushader.json");
    QString error;
    REQUIRE(document.ApplyRestirTemplate(ROOT_GRAPH, QStringLiteral("Lighting"), error) ==
            RenderGraphDocumentStatus::Ok);
    QJsonObject manifest = QJsonDocument::fromJson(document.GetDraft(manifestFile)).object();
    QString expectedIdentity;
    bool isSettingCollision = false;
    SECTION("program definition")
    {
        QJsonArray programs = manifest.value(QStringLiteral("programs")).toArray();
        for (qsizetype index = 0; index < programs.size(); ++index)
        {
            QJsonObject program = programs.at(index).toObject();
            if (program.value(QStringLiteral("id")).toString() == QStringLiteral("RestirGenerate"))
            {
                expectedIdentity = program.value(QStringLiteral("id")).toString();
                program.insert(QStringLiteral("function"), QStringLiteral("GenerateCustomRay"));
                programs.replace(index, program);
            }
        }
        manifest.insert(QStringLiteral("programs"), programs);
        REQUIRE(document.SetText(manifestFile, EncodeCanonicalJson(manifest)) == RenderGraphDocumentStatus::Ok);
    }
    SECTION("source contents")
    {
        expectedIdentity = QStringLiteral("restir_di/main_shaders/reservoir.luslh");
        REQUIRE(document.SetText(expectedIdentity, document.GetDraft(expectedIdentity) + "\n// Authored change.\n") ==
                RenderGraphDocumentStatus::Ok);
    }
    SECTION("setting definition")
    {
        QJsonArray settings = manifest.value(QStringLiteral("settings")).toArray();
        REQUIRE(settings.isEmpty() == false);
        QJsonObject setting = settings.first().toObject();
        expectedIdentity = setting.value(QStringLiteral("id")).toString();
        isSettingCollision = true;
        setting.insert(QStringLiteral("maximum"), 2);
        settings.replace(0, setting);
        manifest.insert(QStringLiteral("settings"), settings);
        REQUIRE(document.SetText(manifestFile, EncodeCanonicalJson(manifest)) == RenderGraphDocumentStatus::Ok);
    }
    REQUIRE(expectedIdentity.isEmpty() == false);
    RenderGraphSnapshot before;
    const QStringList files = document.GetFiles();
    for (const QString& file : files)
    {
        before.Files.insert(file, document.GetDraft(file));
    }
    // Approve whatever the numbered copy adds; this test is about names, not admission limits.
    constexpr int32 APPROVED_PROGRAMS = 64;
    RenderGraphTemplateBudgetIncrease budget;
    budget.ApprovedPrograms = APPROVED_PROGRAMS;
    QString notice;
    REQUIRE(document.ApplyConfigurationTemplate(ROOT_GRAPH,
                                                QStringLiteral("OtherLighting"),
                                                QStringLiteral("restir-di"),
                                                error,
                                                {},
                                                &budget,
                                                &notice) == RenderGraphDocumentStatus::Ok);
    // Every authored file keeps its bytes; only the manifest and root gain the new import.
    for (const QString& file : files)
    {
        if (file != manifestFile && file != ROOT_GRAPH)
        {
            INFO(file.toStdString());
            CHECK(document.GetDraft(file) == before.Files.value(file));
        }
    }
    const QJsonObject merged = QJsonDocument::fromJson(document.GetDraft(manifestFile)).object();
    const QByteArray library = document.GetDraft(QStringLiteral("OtherLighting.lurender.json"));
    if (isSettingCollision == true)
    {
        // The authored definition stays; the import's sources spell the numbered setting.
        const QString renamed = expectedIdentity + QStringLiteral("_2");
        bool hasAuthored = false;
        bool hasRenamed = false;
        for (const QJsonValueConstRef value : merged.value(QStringLiteral("settings")).toArray())
        {
            const QJsonObject setting = value.toObject();
            hasAuthored = hasAuthored || (setting.value(QStringLiteral("id")).toString() == expectedIdentity &&
                                          setting.value(QStringLiteral("maximum")).toInt() == 2);
            hasRenamed = hasRenamed || setting.value(QStringLiteral("id")).toString() == renamed;
        }
        CHECK(hasAuthored == true);
        CHECK(hasRenamed == true);
        CHECK(notice.contains(renamed) == true);
        bool isSpelled = false;
        for (const QString& file : document.GetFiles())
        {
            isSpelled = isSpelled || ((file.endsWith(QStringLiteral(".slang")) == true ||
                                       file.endsWith(QStringLiteral(".lusl")) == true ||
                                       file.endsWith(QStringLiteral(".luslh")) == true) &&
                                      document.GetDraft(file).contains(renamed.toUtf8()) == true);
        }
        CHECK(isSpelled == true);
        return;
    }
    // A program or source collision moves the whole import to the second instance.
    CHECK(notice.contains(QStringLiteral("restir_di_2/")) == true);
    CHECK(library.contains("Restir2Generate") == true);
    CHECK(library.contains("\"RestirGenerate\"") == false);
    CHECK(document.GetDraft(QStringLiteral("restir_di_2/main_shaders/generate.lusl")).isEmpty() == false);
    CHECK(document.GetDraft(QStringLiteral("restir_di_2/main_shaders/reservoir.luslh")).contains("Authored change") ==
          false);
    // A further import shares the identical second instance instead of making a third.
    REQUIRE(document.ApplyConfigurationTemplate(ROOT_GRAPH,
                                                QStringLiteral("ThirdLighting"),
                                                QStringLiteral("restir-di"),
                                                error,
                                                {},
                                                &budget,
                                                &notice) == RenderGraphDocumentStatus::Ok);
    CHECK(document.GetDraft(QStringLiteral("ThirdLighting.lurender.json")).contains("Restir2Generate") == true);
    for (const QString& file : document.GetFiles())
    {
        CHECK(file.startsWith(QStringLiteral("restir_di_3/")) == false);
    }
}

TEST_CASE("Template dialog proposes a configuration name that does not collide",
          "[editor][render-graph][template-instance]")
{
    QTemporaryDir project;
    RendererWorkspace workspace({});
    workspace.SetProject(project.path(), 1);
    tests::SetTemplateAuthoringProfiles(workspace.GetDocument());
    workspace.SetLivePreview(false);
    CHECK(workspace.MakeTemplateConfigurationName(QStringLiteral("RestirDi")) == QStringLiteral("RestirDi"));
    REQUIRE(workspace.ApplyConfigurationTemplate(QStringLiteral("RestirDi"), QStringLiteral("restir-di")) == true);
    // Inside the new library its nonempty configuration is taken; on the root its library file is.
    CHECK(workspace.MakeTemplateConfigurationName(QStringLiteral("RestirDi")) == QStringLiteral("RestirDi2"));
    CHECK(workspace.MakeTemplateConfigurationName(QStringLiteral("Fresh")) == QStringLiteral("Fresh"));
}

TEST_CASE("Template instance names number directories, prefixes and whole identifiers",
          "[editor][render-graph][template-instance]")
{
    TemplateInstance first;
    CHECK(GetInstanceDirectory(QStringLiteral("restir_di/"), first) == QStringLiteral("restir_di/"));
    CHECK(GetInstancePrefix(QStringLiteral("Restir"), first) == QStringLiteral("Restir"));
    TemplateInstance second;
    second.Number = 2;
    CHECK(GetInstanceDirectory(QStringLiteral("restir_di/"), second) == QStringLiteral("restir_di_2/"));
    CHECK(GetInstancePrefix(QStringLiteral("Restir"), second) == QStringLiteral("Restir2"));
    second.Renames.insert(QStringLiteral("RESTIR_COUNT"), QStringLiteral("RESTIR_COUNT_2"));
    CHECK(RenameTemplateIdentifiers("uint a = RESTIR_COUNT; uint b = RESTIR_COUNT_MAX; // RESTIR_COUNT\n", second) ==
          QByteArray("uint a = RESTIR_COUNT_2; uint b = RESTIR_COUNT_MAX; // RESTIR_COUNT_2\n"));
    RenderGraphSnapshot snapshot;
    snapshot.Files.insert(QStringLiteral("a.slang"), QByteArray("authored"));
    TemplateInstance instance;
    CHECK(InsertTemplateSource(snapshot, QStringLiteral("a.slang"), QByteArray("authored"), instance) == true);
    CHECK(instance.HasCollision == false);
    CHECK(InsertTemplateSource(snapshot, QStringLiteral("a.slang"), QByteArray("template"), instance) == false);
    CHECK(instance.HasCollision == true);
    CHECK(snapshot.Files.value(QStringLiteral("a.slang")) == QByteArray("authored"));
    const QJsonObject setting{{QStringLiteral("id"), QStringLiteral("COUNT")},
                              {QStringLiteral("label"), QStringLiteral("Count")},
                              {QStringLiteral("type"), QStringLiteral("UInt32")},
                              {QStringLiteral("minimum"), 1},
                              {QStringLiteral("maximum"), 8},
                              {QStringLiteral("value"), 4}};
    QJsonObject authored = setting;
    authored.insert(QStringLiteral("maximum"), 2);
    QJsonObject renamedAuthored = setting;
    renamedAuthored.insert(QStringLiteral("id"), QStringLiteral("COUNT_2"));
    renamedAuthored.insert(QStringLiteral("maximum"), 3);
    const QJsonObject manifest{{QStringLiteral("settings"), QJsonArray{authored, renamedAuthored}}};
    TemplateInstance settings;
    const QJsonArray additions = RenameTemplateSettings(manifest, QJsonArray{setting}, settings);
    REQUIRE(additions.size() == 1);
    CHECK(additions.first().toObject().value(QStringLiteral("id")).toString() == QStringLiteral("COUNT_3"));
    CHECK(settings.Renames.value(QStringLiteral("COUNT")) == QStringLiteral("COUNT_3"));
}

TEST_CASE("ReSTIR library import preserves legacy callbacks and extends a custom payload",
          "[editor][render-graph][restir-library]")
{
    QTemporaryDir package;
    const QString source = QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT "/tests/sdk_consumer/rg2/raytracing/");
    const QString manifestFile = QStringLiteral("main.lushader.json");
    REQUIRE(QDir().mkpath(QDir(package.path()).filePath(QStringLiteral("main_shaders"))) == true);
    for (const QString& name : {ROOT_GRAPH,
                                QStringLiteral("main_shaders/geometry.slang"),
                                QStringLiteral("main_shaders/color.slang"),
                                QStringLiteral("main_shaders/depth.slang"),
                                QStringLiteral("main_shaders/generate.slang"),
                                QStringLiteral("main_shaders/miss.slang"),
                                QStringLiteral("main_shaders/closest.slang")})
    {
        REQUIRE(QFile::copy(source + name, QDir(package.path()).filePath(name)) == true);
    }
    QFile sourceManifest(source + manifestFile + QStringLiteral(".in"));
    REQUIRE(sourceManifest.open(QIODevice::ReadOnly) == true);
    QJsonObject manifest =
        QJsonDocument::fromJson(sourceManifest.readAll().replace("@RG2_TEST_PROFILES@", "[\"metal\",\"wgsl\"]"))
            .object();
    QJsonArray techniques = manifest.value(QStringLiteral("techniques")).toArray();
    for (qsizetype index = 0; index < techniques.size(); ++index)
    {
        QJsonObject technique = techniques.at(index).toObject();
        if (technique.value(QStringLiteral("id")).toString() == QStringLiteral("RendererTriangles.RayTracing"))
        {
            technique.insert(QStringLiteral("scene_interface"),
                             QJsonObject{{QStringLiteral("version"), 1},
                                         {QStringLiteral("surface_queries"), 1},
                                         {QStringLiteral("visibility_queries"), 1},
                                         {QStringLiteral("payload"), QStringLiteral("custom_payload.slang")}});
            techniques.replace(index, technique);
        }
    }
    manifest.insert(QStringLiteral("techniques"), techniques);
    const QByteArray customPayload = QByteArrayLiteral("struct ScenePayload { float3 Radiance; uint BounceCount; };\n");
    QFile payload(QDir(package.path()).filePath(QStringLiteral("custom_payload.slang")));
    REQUIRE(payload.open(QIODevice::WriteOnly) == true);
    REQUIRE(payload.write(customPayload) == customPayload.size());
    payload.close();
    QFile destinationManifest(QDir(package.path()).filePath(manifestFile));
    REQUIRE(destinationManifest.open(QIODevice::WriteOnly) == true);
    REQUIRE(destinationManifest.write(EncodeCanonicalJson(manifest)) > 0);
    destinationManifest.close();
    RenderGraphDocument document;
    REQUIRE(document.Load(package.path(), ROOT_GRAPH) == RenderGraphDocumentStatus::Ok);
    const QByteArray oldClosest = document.GetDraft(QStringLiteral("main_shaders/closest.slang"));
    const QByteArray oldGenerate = document.GetDraft(QStringLiteral("main_shaders/generate.slang"));
    QString error;
    REQUIRE(document.ApplyRestirTemplate(ROOT_GRAPH, QStringLiteral("Lighting"), error) ==
            RenderGraphDocumentStatus::Ok);
    CHECK(document.GetDraft(QStringLiteral("custom_payload.slang")) == customPayload);
    CHECK(document.GetDraft(QStringLiteral("main_shaders/closest.slang")) == oldClosest);
    CHECK(document.GetDraft(QStringLiteral("main_shaders/generate.slang")) == oldGenerate);
    const QByteArray mergedPayload = document.GetDraft(QStringLiteral("restir_di/main_shaders/payload.slang"));
    CHECK(mergedPayload.contains("BounceCount") == true);
    CHECK(mergedPayload.contains("RayLaunch Launch;") == true);
    // Both the old legacy pipeline and new ordered pipeline remain buildable root configurations.
    QJsonObject root;
    REQUIRE(document.GetGraph(ROOT_GRAPH, root) == true);
    QJsonArray configurations = root.value(QStringLiteral("configurations")).toArray();
    QJsonObject original = configurations.first().toObject();
    QJsonObject lighting = original;
    lighting.insert(QStringLiteral("id"), QStringLiteral("Lighting"));
    QJsonArray originalNodes;
    QJsonArray lightingNodes;
    for (const QJsonValueConstRef value : original.value(QStringLiteral("nodes")).toArray())
    {
        const QJsonObject node = value.toObject();
        if (node.value(QStringLiteral("id")).toString() == QStringLiteral("Lighting"))
        {
            continue;
        }
        originalNodes.append(node);
        lightingNodes.append(node.value(QStringLiteral("id")).toString() == QStringLiteral("trace")
                                 ? QJsonObject{{QStringLiteral("id"), QStringLiteral("trace")},
                                               {QStringLiteral("kind"), QStringLiteral("Subgraph")},
                                               {QStringLiteral("asset"), QStringLiteral("Lighting.lurender.json")},
                                               {QStringLiteral("configuration"), QStringLiteral("Lighting")}}
                                 : node);
    }
    original.insert(QStringLiteral("nodes"), originalNodes);
    lighting.insert(QStringLiteral("nodes"), lightingNodes);
    configurations.replace(0, original);
    configurations.append(lighting);
    root.insert(QStringLiteral("configurations"), configurations);
    REQUIRE(document.SetText(ROOT_GRAPH, EncodeCanonicalJson(root)) == RenderGraphDocumentStatus::Ok);
    const QString fixture = qEnvironmentVariable("LUDUS_RESTIR_LEGACY_FIXTURE");
    if (fixture.isEmpty() == false)
    {
        REQUIRE(document.WriteSnapshot(fixture) == RenderGraphDocumentStatus::Ok);
    }
}

TEST_CASE("Visibility configurations apply from the canvas and preserve authored sources",
          "[editor][render-graph][visibility-configuration]")
{
    QString identity;
    SECTION("visibility buffer and depth")
    {
        identity = QStringLiteral("visibility-buffer");
    }
    SECTION("opaque material resolve")
    {
        identity = QStringLiteral("opaque-material-resolve");
    }
    SECTION("barebones secondary rays")
    {
        identity = QStringLiteral("secondary-ray-starter");
    }
    SECTION("visibility and secondary rays")
    {
        identity = QStringLiteral("visibility-secondary-rays");
    }
    SECTION("visibility and tiled direct lighting")
    {
        identity = QStringLiteral("tiled-vbuffer-nee");
    }
    const bool hasSecondaryRays = identity == QStringLiteral("visibility-secondary-rays");
    const bool hasTiledLighting = identity == QStringLiteral("tiled-vbuffer-nee");
    const bool hasOpaqueResolve = identity == QStringLiteral("opaque-material-resolve");
    const bool hasShadedOutput = identity != QStringLiteral("visibility-buffer");
    QTemporaryDir project;
    QWidget properties;
    RendererWorkspace workspace({FindTemplatePython(), {}, QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT)});
    workspace.SetProject(project.path(), 1);
    tests::SetTemplateAuthoringProfiles(workspace.GetDocument());
    workspace.SetLivePreview(false);
    QWidget* inspector = workspace.TakeInspectorPanel(&properties);
    inspector->hide();
    properties.hide();
    workspace.show();
    const QJsonObject originalRoot = QJsonDocument::fromJson(workspace.GetDocument().GetDraft(ROOT_GRAPH)).object();
    if (hasOpaqueResolve == false)
    {
        REQUIRE(workspace.CreateSubgraph(QStringLiteral("VisibilityLibrary")) == true);
        REQUIRE(workspace.CreateConfiguration(QStringLiteral("Visibility")) == true);
    }
    RenderGraphDocument& document = workspace.GetDocument();
    const QString library = hasOpaqueResolve == true ? QStringLiteral("Visibility.lurender.json")
                                                     : QStringLiteral("VisibilityLibrary.lurender.json");
    const QString manifest = QStringLiteral("main.lushader.json");
    const QByteArray beforeLibrary = document.GetDraft(library);
    const QByteArray beforeManifest = document.GetDraft(manifest);
    const QByteArray beforeGeometry = document.GetDraft(QStringLiteral("main_shaders/geometry.lusl"));
    const QStringList beforeFiles = document.GetFiles();
    QTimer::singleShot(0, &workspace, [&workspace, &identity]() {
        QMenu* menuOrNull = qobject_cast<QMenu*>(QApplication::activePopupWidget());
        REQUIRE(menuOrNull != nullptr);
        QAction* actionOrNull =
            menuOrNull->findChild<QAction*>(QStringLiteral("renderGraphApplyConfigurationTemplate"));
        REQUIRE(actionOrNull != nullptr);
        menuOrNull->close();
        QTimer::singleShot(0, &workspace, [&identity]() {
            QDialog* dialogOrNull = qobject_cast<QDialog*>(QApplication::activeModalWidget());
            REQUIRE(dialogOrNull != nullptr);
            QComboBox* choiceOrNull =
                dialogOrNull->findChild<QComboBox*>(QStringLiteral("renderGraphConfigurationTemplate"));
            REQUIRE(choiceOrNull != nullptr);
            const int32 selected = choiceOrNull->findData(identity);
            REQUIRE(selected >= 0);
            choiceOrNull->setCurrentIndex(selected);
            QLineEdit* nameOrNull =
                dialogOrNull->findChild<QLineEdit*>(QStringLiteral("renderGraphTemplateConfiguration"));
            REQUIRE(nameOrNull != nullptr);
            if (identity == QStringLiteral("opaque-material-resolve"))
            {
                CHECK(nameOrNull->text() == QStringLiteral("OpaqueMaterialResolve"));
                nameOrNull->setText(QStringLiteral("Visibility"));
            }
            else
            {
                CHECK(nameOrNull->text() == QStringLiteral("Visibility"));
            }
            QDialogButtonBox* buttonsOrNull = dialogOrNull->findChild<QDialogButtonBox*>();
            REQUIRE(buttonsOrNull != nullptr);
            buttonsOrNull->button(QDialogButtonBox::Apply)->click();
            CHECK(dialogOrNull->isVisible() == false);
            dialogOrNull->reject();
        });
        actionOrNull->trigger();
    });
    RenderGraphCanvas& canvas = workspace.GetCanvas();
    const QPoint position = PrepareBlankCanvasPoint(canvas);
    QContextMenuEvent context(QContextMenuEvent::Mouse, position, canvas.viewport()->mapToGlobal(position));
    QApplication::sendEvent(canvas.viewport(), &context);
    CHECK(inspector->isVisible() == false);
    CHECK(canvas.GetConfiguration() == QStringLiteral("Visibility"));
    if (hasOpaqueResolve == true)
    {
        CHECK(document.GetDraft(ROOT_GRAPH).contains("Visibility.lurender.json") == true);
        const QString producerFile = QStringLiteral("visibility_buffer/library.lurender.json");
        CHECK(document.GetDraft(library).contains(producerFile.toUtf8()) == true);
        CHECK(document.GetDraft(library).contains("VisibilityResolveOpaqueMaterial") == true);
        CHECK(document.GetDraft(library).contains("TriangleLoop") == true);
        CHECK(document.GetDraft(producerFile).contains("VisibilityGeometry") == true);
        CHECK(document.GetDraft(QStringLiteral("opaque_material_resolve/main_shaders/resolve.lusl"))
                  .contains("LoadVisibilitySurface") == true);
    }
    else if (identity == QStringLiteral("secondary-ray-starter"))
    {
        CHECK(document.GetDraft(library).contains("visibility_buffer/library.lurender.json") == true);
        CHECK(document.GetDraft(library).contains("StarterGenerate") == true);
        CHECK(document.GetDraft(library).contains("ComputeBvh") == true);
        CHECK(document.GetDraft(QStringLiteral("secondary_ray_starter/main_shaders/generate.lusl"))
                  .contains("LoadVisibilitySurface") == true);
    }
    else
    {
        REQUIRE(document.GetDraft(library).contains("VisibilityGeometry") == true);
    }
    CHECK(document.GetDraft(library).contains("VisibilitySecondaryGenerate") == hasSecondaryRays);
    CHECK(document.GetDraft(library).contains("TiledNeeShade") == hasTiledLighting);
    // The tiles, prefix and shade callbacks arrive with the table header they include.
    CHECK(document.GetDraft(QStringLiteral("tiled_vbuffer_nee/main_shaders/tile_table.luslh")).isEmpty() ==
          (hasTiledLighting == false));
    if (hasTiledLighting == true)
    {
        const QJsonArray techniques =
            QJsonDocument::fromJson(document.GetDraft(manifest)).object().value(QStringLiteral("techniques")).toArray();
        bool hasLightQuery = false;
        for (const QJsonValueConstRef technique : techniques)
        {
            const QJsonObject interface = technique.toObject().value(QStringLiteral("scene_interface")).toObject();
            hasLightQuery = hasLightQuery || (interface.value(QStringLiteral("visibility_buffer")).toBool() == true &&
                                              interface.value(QStringLiteral("visibility_queries")).toInt() >= 1);
        }
        CHECK(hasLightQuery == true);
    }
    CHECK(document.GetDraft(QStringLiteral("main_shaders/geometry.lusl")) == beforeGeometry);
    CHECK(document.GetDraft(QStringLiteral("visibility_buffer/main_shaders/color.lusl")).contains("EncodeVisibility") ==
          true);
    const QByteArray afterLibrary = document.GetDraft(library);
    const QByteArray afterManifest = document.GetDraft(manifest);
    workspace.Undo();
    CHECK(document.GetDraft(library) == beforeLibrary);
    CHECK(document.GetDraft(manifest) == beforeManifest);
    CHECK(document.GetFiles() == beforeFiles);
    workspace.Redo();
    CHECK(document.GetDraft(library) == afterLibrary);
    CHECK(document.GetDraft(manifest) == afterManifest);
    CHECK(workspace.ApplyConfigurationTemplate(QStringLiteral("Visibility"), identity) == false);
    CHECK(document.GetDraft(library) == afterLibrary);
    CHECK(document.GetDraft(manifest) == afterManifest);

    // Route the parent's existing raster connections through the selected configuration.
    QJsonObject root;
    REQUIRE(document.GetGraph(ROOT_GRAPH, root) == true);
    QJsonArray configurations = root.value(QStringLiteral("configurations")).toArray();
    QJsonObject parent = configurations.first().toObject();
    QJsonArray nodes;
    for (const QJsonValueConstRef value : parent.value(QStringLiteral("nodes")).toArray())
    {
        QJsonObject node = value.toObject();
        if (node.value(QStringLiteral("kind")) == QStringLiteral("Subgraph"))
        {
            const QString selectedNode =
                hasOpaqueResolve == true ? QStringLiteral("Visibility") : QStringLiteral("raster");
            if (node.value(QStringLiteral("id")) != selectedNode)
            {
                continue;
            }
            if (hasOpaqueResolve == true)
            {
                // Wire the node that Apply inserted, retaining its asset and configuration.
                node.insert(QStringLiteral("id"), QStringLiteral("raster"));
            }
            else
            {
                node.insert(QStringLiteral("asset"), library);
                node.insert(QStringLiteral("configuration"), QStringLiteral("Visibility"));
            }
        }
        nodes.append(node);
    }
    QJsonArray edges;
    for (const QJsonValueConstRef value : parent.value(QStringLiteral("edges")).toArray())
    {
        QJsonObject edge = value.toObject();
        if ((hasShadedOutput == true && edge.value(QStringLiteral("to")) == QStringLiteral("raster.depth")) ||
            edge.value(QStringLiteral("to")) == QStringLiteral("raster.bakedLighting"))
        {
            continue;
        }
        if (hasShadedOutput == false)
        {
            if (edge.value(QStringLiteral("to")) == QStringLiteral("raster.color"))
                edge.insert(QStringLiteral("to"), QStringLiteral("raster.visibility"));
            if (edge.value(QStringLiteral("from")) == QStringLiteral("raster.color"))
                edge.insert(QStringLiteral("from"), QStringLiteral("raster.visibility"));
        }
        edges.append(edge);
    }
    parent.insert(QStringLiteral("nodes"), nodes);
    parent.insert(QStringLiteral("edges"), edges);
    configurations.replace(0, parent);
    QJsonObject originalConfiguration =
        originalRoot.value(QStringLiteral("configurations")).toArray().first().toObject();
    originalConfiguration.insert(QStringLiteral("id"), QStringLiteral("Original"));
    configurations.append(originalConfiguration);
    root.insert(QStringLiteral("configurations"), configurations);
    REQUIRE(document.SetText(ROOT_GRAPH, EncodeCanonicalJson(root)) == RenderGraphDocumentStatus::Ok);
    REQUIRE(workspace.Save() == true);
    QSignalSpy finished(&workspace, &RendererWorkspace::JobFinished);
    REQUIRE(workspace.Validate() == true);
    REQUIRE(finished.wait(TEMPLATE_JOB_TIMEOUT_MILLISECONDS) == true);
    INFO(workspace.GetLastResult().Message.toStdString());
    CHECK(workspace.GetLastResult().IsSuccessful == true);
    RenderGraphDocument reloaded;
    REQUIRE(reloaded.Load(document.GetPackageRoot(), ROOT_GRAPH) == RenderGraphDocumentStatus::Ok);
    CHECK(reloaded.GetDraft(library) == afterLibrary);
    const QString fixture = qEnvironmentVariable("LUDUS_VISIBILITY_CONFIGURATION_FIXTURE");
    if (fixture.isEmpty() == false)
    {
        const QString destination = QDir(fixture).filePath(identity);
        REQUIRE(QDir().mkpath(destination) == true);
        REQUIRE(document.WriteSnapshot(destination) == RenderGraphDocumentStatus::Ok);
    }
}

TEST_CASE("Root visibility insertion is atomic on library collisions and unsupported ray versions",
          "[editor][render-graph][visibility-configuration]")
{
    QTemporaryDir project;
    RendererWorkspace workspace({});
    workspace.SetProject(project.path(), 1);
    tests::SetTemplateAuthoringProfiles(workspace.GetDocument());
    workspace.SetLivePreview(false);
    RenderGraphDocument& document = workspace.GetDocument();
    const QByteArray beforeRoot = document.GetDraft(ROOT_GRAPH);
    const QByteArray beforeManifest = document.GetDraft(QStringLiteral("main.lushader.json"));
    REQUIRE(workspace.ApplyConfigurationTemplate(QStringLiteral("Visibility"), QStringLiteral("visibility-buffer")) ==
            true);
    CHECK(document.GetDraft(ROOT_GRAPH).contains("Visibility.lurender.json") == true);
    CHECK(document.GetDraft(QStringLiteral("Visibility.lurender.json")).contains("VisibilityGeometry") == true);
    workspace.Undo();
    CHECK(document.GetDraft(ROOT_GRAPH) == beforeRoot);
    CHECK(document.GetDraft(QStringLiteral("main.lushader.json")) == beforeManifest);
    workspace.Redo();
    const QByteArray insertedRoot = document.GetDraft(ROOT_GRAPH);
    QString error;
    CHECK(document.ApplyConfigurationTemplate(ROOT_GRAPH,
                                              QStringLiteral("Visibility"),
                                              QStringLiteral("visibility-buffer"),
                                              error) == RenderGraphDocumentStatus::Conflict);
    CHECK(document.GetDraft(ROOT_GRAPH) == insertedRoot);
    workspace.Undo();
    REQUIRE(workspace.ApplyRestirTemplate(QStringLiteral("Lighting")) == true);
    QJsonObject incompatible =
        QJsonDocument::fromJson(document.GetDraft(QStringLiteral("main.lushader.json"))).object();
    QJsonObject budgets = incompatible.value(QStringLiteral("budgets")).toObject();
    budgets.insert(QStringLiteral("programs"), 32);
    incompatible.insert(QStringLiteral("budgets"), budgets);
    QJsonArray techniques = incompatible.value(QStringLiteral("techniques")).toArray();
    for (qsizetype index = 0; index < techniques.size(); ++index)
    {
        QJsonObject technique = techniques.at(index).toObject();
        if (technique.value(QStringLiteral("id")) == QStringLiteral("RendererTriangles.RayTracing"))
        {
            QJsonObject interface = technique.value(QStringLiteral("scene_interface")).toObject();
            interface.insert(QStringLiteral("version"), 2);
            technique.insert(QStringLiteral("scene_interface"), interface);
            techniques.replace(index, technique);
        }
    }
    incompatible.insert(QStringLiteral("techniques"), techniques);
    REQUIRE(document.SetText(QStringLiteral("main.lushader.json"), EncodeCanonicalJson(incompatible)) ==
            RenderGraphDocumentStatus::Ok);
    const QStringList files = document.GetFiles();
    const QByteArray restirManifest = document.GetDraft(QStringLiteral("main.lushader.json"));
    CHECK(document.ApplyConfigurationTemplate(ROOT_GRAPH,
                                              QStringLiteral("Reflections"),
                                              QStringLiteral("visibility-secondary-rays"),
                                              error) == RenderGraphDocumentStatus::Conflict);
    CHECK(error.contains(QStringLiteral("version")) == true);
    CHECK(document.GetDraft(QStringLiteral("main.lushader.json")) == restirManifest);
    CHECK(document.GetFiles() == files);
}

TEST_CASE("Visibility imports reuse compatible shader records and number around conflicting edits",
          "[editor][render-graph][visibility-configuration]")
{
    QTemporaryDir project;
    RendererWorkspace workspace({});
    workspace.SetProject(project.path(), 1);
    tests::SetTemplateAuthoringProfiles(workspace.GetDocument());
    workspace.SetLivePreview(false);
    RenderGraphDocument& document = workspace.GetDocument();
    QString error;
    REQUIRE(document.ApplyConfigurationTemplate(ROOT_GRAPH,
                                                QStringLiteral("Visibility"),
                                                QStringLiteral("visibility-buffer"),
                                                error) == RenderGraphDocumentStatus::Ok);
    const QString shader = QStringLiteral("visibility_buffer/main_shaders/color.lusl");
    const QByteArray original = document.GetDraft(shader);
    REQUIRE(document.ApplyConfigurationTemplate(ROOT_GRAPH,
                                                QStringLiteral("Reflections"),
                                                QStringLiteral("visibility-secondary-rays"),
                                                error) == RenderGraphDocumentStatus::Ok);
    CHECK(document.GetDraft(shader) == original);
    REQUIRE(document.ApplyConfigurationTemplate(ROOT_GRAPH,
                                                QStringLiteral("MoreReflections"),
                                                QStringLiteral("visibility-secondary-rays"),
                                                error) == RenderGraphDocumentStatus::Ok);
    SECTION("changed reserved source")
    {
        REQUIRE(document.SetText(shader, original + QByteArray("\n// Authored edit.\n")) ==
                RenderGraphDocumentStatus::Ok);
        const QByteArray edited = document.GetDraft(shader);
        constexpr int32 APPROVED_PROGRAMS = 64;
        RenderGraphTemplateBudgetIncrease budget;
        budget.ApprovedPrograms = APPROVED_PROGRAMS;
        QString notice;
        REQUIRE(document.ApplyConfigurationTemplate(ROOT_GRAPH,
                                                    QStringLiteral("Numbered"),
                                                    QStringLiteral("visibility-secondary-rays"),
                                                    error,
                                                    {},
                                                    &budget,
                                                    &notice) == RenderGraphDocumentStatus::Ok);
        // The edit stays, and the shared raster producer is numbered with the rays that use it.
        CHECK(document.GetDraft(shader) == edited);
        CHECK(document.GetDraft(QStringLiteral("visibility_buffer_2/main_shaders/color.lusl")) == original);
        const QByteArray library = document.GetDraft(QStringLiteral("Numbered.lurender.json"));
        CHECK(library.contains("Visibility2Geometry") == true);
        CHECK(library.contains("VisibilitySecondary2") == true);
        CHECK(notice.contains(QStringLiteral("visibility_secondary_rays_2/")) == true);
        return;
    }
    SECTION("incompatible shared payload")
    {
        // The imported callbacks use the engine's default payload until the project authors its own.
        const QString payload =
            QStringLiteral("main_shaders/authored_payload") + GetShaderIncludeSuffix(RenderGraphShaderLanguage::Slang);
        QString createError;
        REQUIRE(document.CreateSharedShaderSource(payload,
                                                  RenderGraphShaderLanguage::Slang,
                                                  createError,
                                                  QByteArray("struct ScenePayload { float3 Changed; };\n")) ==
                RenderGraphDocumentStatus::Ok);
        QJsonObject manifest =
            QJsonDocument::fromJson(document.GetDraft(QStringLiteral("main.lushader.json"))).object();
        QJsonArray techniques = manifest.value(QStringLiteral("techniques")).toArray();
        for (qsizetype index = 0; index < techniques.size(); ++index)
        {
            QJsonObject technique = techniques.at(index).toObject();
            if (technique.value(QStringLiteral("id")) == QStringLiteral("RendererTriangles.RayTracing"))
            {
                QJsonObject interface = technique.value(QStringLiteral("scene_interface")).toObject();
                interface.insert(QStringLiteral("payload"), payload);
                technique.insert(QStringLiteral("scene_interface"), interface);
                techniques.replace(index, technique);
            }
        }
        manifest.insert(QStringLiteral("techniques"), techniques);
        REQUIRE(document.SetText(QStringLiteral("main.lushader.json"), EncodeCanonicalJson(manifest)) ==
                RenderGraphDocumentStatus::Ok);
        // The compute resolve uses the scene interface without reading the authored ray payload.
        RenderGraphTemplateBudgetIncrease budget;
        budget.ApprovedPrograms = 64;
        REQUIRE(document.ApplyConfigurationTemplate(ROOT_GRAPH,
                                                    QStringLiteral("Resolve"),
                                                    QStringLiteral("opaque-material-resolve"),
                                                    error,
                                                    {},
                                                    &budget) == RenderGraphDocumentStatus::Ok);
    }
    // A shared payload without the fields every ray callback needs is not a name collision.
    const QByteArray beforeRoot = document.GetDraft(ROOT_GRAPH);
    const QByteArray beforeManifest = document.GetDraft(QStringLiteral("main.lushader.json"));
    const QByteArray beforeShader = document.GetDraft(shader);
    const QStringList beforeFiles = document.GetFiles();
    CHECK(document.ApplyConfigurationTemplate(ROOT_GRAPH,
                                              QStringLiteral("Conflicting"),
                                              QStringLiteral("visibility-secondary-rays"),
                                              error) == RenderGraphDocumentStatus::Conflict);
    CHECK(document.GetDraft(ROOT_GRAPH) == beforeRoot);
    CHECK(document.GetDraft(QStringLiteral("main.lushader.json")) == beforeManifest);
    CHECK(document.GetDraft(shader) == beforeShader);
    CHECK(document.GetFiles() == beforeFiles);
}

TEST_CASE("Opaque resolve keeps an edited visibility producer when inserted again",
          "[editor][render-graph][visibility-configuration]")
{
    QTemporaryDir project;
    RendererWorkspace workspace({});
    workspace.SetProject(project.path(), 1);
    RenderGraphDocument& document = workspace.GetDocument();
    tests::SetTemplateAuthoringProfiles(document);
    const QString identity = QStringLiteral("opaque-material-resolve");
    const QString producer = QStringLiteral("visibility_buffer/library.lurender.json");
    QString error;
    REQUIRE(document.ApplyConfigurationTemplate(ROOT_GRAPH, QStringLiteral("First"), identity, error) ==
            RenderGraphDocumentStatus::Ok);
    QJsonObject edited;
    REQUIRE(document.GetGraph(producer, edited) == true);
    edited.insert(QStringLiteral("id"), QStringLiteral("MyVisibilityLibrary"));
    const QByteArray authored = EncodeCanonicalJson(edited);
    REQUIRE(document.SetText(producer, authored) == RenderGraphDocumentStatus::Ok);
    RenderGraphTemplateBudgetIncrease budget;
    budget.ApprovedPrograms = 64;
    REQUIRE(document.ApplyConfigurationTemplate(ROOT_GRAPH, QStringLiteral("Second"), identity, error, {}, &budget) ==
            RenderGraphDocumentStatus::Ok);
    CHECK(document.GetDraft(producer) == authored);
    CHECK(document.GetDraft(QStringLiteral("First.lurender.json")).contains(producer.toUtf8()) == true);
    const QString secondProducer = QStringLiteral("visibility_buffer_2/library.lurender.json");
    CHECK(document.GetDraft(QStringLiteral("Second.lurender.json")).contains(secondProducer.toUtf8()) == true);
    CHECK(document.GetDraft(secondProducer).contains("Visibility2Geometry") == true);
    CHECK(document.GetDraft(QStringLiteral("main.lushader.json")).contains("Visibility2Geometry") == true);
}

TEST_CASE("Visibility import coexists with an authored ray configuration at default budgets",
          "[editor][render-graph][visibility-existing-package]")
{
    QTemporaryDir package;
    const QString existing = qEnvironmentVariable("LUDUS_VISIBILITY_EXISTING_PACKAGE");
    const QString source = existing.isEmpty() == true
                               ? QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT "/tests/sdk_consumer/rg2/raytracing")
                               : existing;
    QDirIterator files(source, QDir::Files, QDirIterator::Subdirectories);
    while (files.hasNext() == true)
    {
        const QString original = files.next();
        const QString relative = QDir(source).relativeFilePath(original);
        const QString destination = QDir(package.path()).filePath(relative);
        REQUIRE(QDir().mkpath(QFileInfo(destination).absolutePath()) == true);
        REQUIRE(QFile::copy(original, destination) == true);
    }
    const QString manifestFile = QStringLiteral("main.lushader.json");
    if (existing.isEmpty() == true)
    {
        QFile input(QDir(package.path()).filePath(manifestFile + QStringLiteral(".in")));
        REQUIRE(input.open(QIODevice::ReadOnly) == true);
        QJsonObject manifest =
            QJsonDocument::fromJson(input.readAll().replace("@RG2_TEST_PROFILES@", "[\"metal\",\"wgsl\"]")).object();
        QJsonArray programs = manifest.value(QStringLiteral("programs")).toArray();
        QJsonObject extra = programs.at(1).toObject();
        extra.insert(QStringLiteral("id"), QStringLiteral("CustomColor"));
        programs.append(extra);
        manifest.insert(QStringLiteral("programs"), programs);
        QFile output(QDir(package.path()).filePath(manifestFile));
        REQUIRE(output.open(QIODevice::WriteOnly) == true);
        REQUIRE(output.write(EncodeCanonicalJson(manifest)) > 0);
    }
    RenderGraphDocument document;
    REQUIRE(document.Load(package.path(), ROOT_GRAPH) == RenderGraphDocumentStatus::Ok);
    RenderGraphSnapshot before;
    for (const QString& file : document.GetFiles())
    {
        before.Files.insert(file, document.GetDraft(file));
    }
    const QString library = document.GetFiles().contains(QStringLiteral("raytracing.lurender.json")) == true
                                ? QStringLiteral("raytracing.lurender.json")
                                : ROOT_GRAPH;
    QString error;
    const RenderGraphDocumentStatus status =
        document.ApplyConfigurationTemplate(library,
                                            QStringLiteral("Hybrid"),
                                            QStringLiteral("visibility-secondary-rays"),
                                            error);
    INFO(error.toStdString());
    REQUIRE(status == RenderGraphDocumentStatus::Ok);
    for (const QString& file : before.Files.keys())
    {
        if (file.endsWith(QStringLiteral(".slang")) == true || file.endsWith(QStringLiteral(".lusl")) == true ||
            file.endsWith(QStringLiteral(".luslh")) == true)
        {
            CHECK(document.GetDraft(file) == before.Files.value(file));
        }
    }
    const QJsonObject manifest = QJsonDocument::fromJson(document.GetDraft(manifestFile)).object();
    CHECK(manifest.value(QStringLiteral("budgets")).toObject().value(QStringLiteral("programs")).toInt() == 16);
    REQUIRE(document.Undo() == true);
    CHECK(document.GetFiles() == before.Files.keys());
    for (const QString& file : before.Files.keys())
    {
        CHECK(document.GetDraft(file) == before.Files.value(file));
    }
    REQUIRE(document.Redo() == true);
    // Keep the original root and select Hybrid as a second root configuration.
    QJsonObject root = QJsonDocument::fromJson(before.Files.value(ROOT_GRAPH)).object();
    QJsonArray configurations = root.value(QStringLiteral("configurations")).toArray();
    QJsonObject hybrid = configurations.first().toObject();
    hybrid.insert(QStringLiteral("id"), QStringLiteral("Hybrid"));
    QJsonArray nodes = hybrid.value(QStringLiteral("nodes")).toArray();
    for (qsizetype index = 0; index < nodes.size(); ++index)
    {
        QJsonObject node = nodes.at(index).toObject();
        if (node.value(QStringLiteral("kind")) == QStringLiteral("RayTracingPipeline"))
        {
            node = QJsonObject{{QStringLiteral("id"), node.value(QStringLiteral("id"))},
                               {QStringLiteral("kind"), QStringLiteral("Subgraph")},
                               {QStringLiteral("asset"), QStringLiteral("Hybrid.lurender.json")},
                               {QStringLiteral("configuration"), QStringLiteral("Hybrid")}};
        }
        else if (node.value(QStringLiteral("asset")) == library)
        {
            node.insert(QStringLiteral("configuration"), QStringLiteral("Hybrid"));
        }
        nodes.replace(index, node);
    }
    hybrid.insert(QStringLiteral("nodes"), nodes);
    configurations.append(hybrid);
    root.insert(QStringLiteral("configurations"), configurations);
    REQUIRE(document.SetText(ROOT_GRAPH, EncodeCanonicalJson(root)) == RenderGraphDocumentStatus::Ok);
    const QString fixture = qEnvironmentVariable("LUDUS_VISIBILITY_EXISTING_FIXTURE");
    if (fixture.isEmpty() == false)
    {
        REQUIRE(QDir().mkpath(fixture) == true);
        REQUIRE(document.WriteSnapshot(fixture) == RenderGraphDocumentStatus::Ok);
    }
}

TEST_CASE("Visibility custom program limits identify the required budget and preserve the draft",
          "[editor][render-graph][visibility-configuration]")
{
    QTemporaryDir project;
    RendererWorkspace workspace({});
    workspace.SetProject(project.path(), 1);
    tests::SetTemplateAuthoringProfiles(workspace.GetDocument());
    workspace.SetLivePreview(false);
    RenderGraphDocument& document = workspace.GetDocument();
    const QString manifestFile = QStringLiteral("main.lushader.json");
    QJsonObject manifest = QJsonDocument::fromJson(document.GetDraft(manifestFile)).object();
    QJsonObject budgets = manifest.value(QStringLiteral("budgets")).toObject();
    budgets.insert(QStringLiteral("programs"), 4);
    manifest.insert(QStringLiteral("budgets"), budgets);
    REQUIRE(document.SetText(manifestFile, EncodeCanonicalJson(manifest)) == RenderGraphDocumentStatus::Ok);
    const QByteArray before = document.GetDraft(manifestFile);
    const QStringList files = document.GetFiles();
    QString error;
    CHECK(document.ApplyConfigurationTemplate(ROOT_GRAPH,
                                              QStringLiteral("Hybrid"),
                                              QStringLiteral("visibility-secondary-rays"),
                                              error) == RenderGraphDocumentStatus::Conflict);
    CHECK(error.contains(QStringLiteral("budgets.programs")) == true);
    CHECK(error.contains(QStringLiteral("needs 9")) == true);
    CHECK(document.GetDraft(manifestFile) == before);
    CHECK(document.GetFiles() == files);
}

TEST_CASE("ReSTIR import rejects a missing declared shader or transitive include before publication",
          "[editor][render-graph][restir-library][restir-sources]")
{
    const QString missing = GENERATE(QStringLiteral("miss.lusl"),
                                     QStringLiteral("reservoir.luslh"),
                                     QStringLiteral("emitter_sampling.luslh"),
                                     QStringLiteral("initial_emitter_sampling.luslh"),
                                     QStringLiteral("initial_candidate_proposal.luslh"),
                                     QStringLiteral("standard_emitter_proposal.luslh"));
    QTemporaryDir project;
    QTemporaryDir templates;
    RendererWorkspace workspace({});
    workspace.SetProject(project.path(), 1);
    tests::SetTemplateAuthoringProfiles(workspace.GetDocument());
    workspace.SetLivePreview(false);
    const QString canonical =
        QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT "/modules/graphics/renderer/render_graphs/restir_di/");
    REQUIRE(QDir().mkpath(QDir(templates.path()).filePath(QStringLiteral("main_shaders"))) == true);
    for (const QString& file : {QStringLiteral("main.lushader.json.in"), QStringLiteral("library.lurender.json")})
    {
        REQUIRE(QFile::copy(canonical + file, QDir(templates.path()).filePath(file)) == true);
    }
    for (const QString& file : QDir(canonical + QStringLiteral("main_shaders")).entryList(QDir::Files))
    {
        if (file != missing)
        {
            REQUIRE(QFile::copy(canonical + QStringLiteral("main_shaders/") + file,
                                QDir(templates.path()).filePath(QStringLiteral("main_shaders/") + file)) == true);
        }
    }
    RenderGraphDocument& document = workspace.GetDocument();
    const QByteArray beforeManifest = document.GetDraft(QStringLiteral("main.lushader.json"));
    RenderGraphSnapshot candidate;
    for (const QString& file : document.GetFiles())
    {
        candidate.Files.insert(file, document.GetDraft(file));
    }
    const QString library = QStringLiteral("raytracing.lurender.json");
    candidate.Files.insert(library,
                           EncodeCanonicalJson(QJsonObject{{QStringLiteral("version"), 2},
                                                           {QStringLiteral("id"), QStringLiteral("RayLibrary")},
                                                           {QStringLiteral("default"), QStringLiteral("RestirDi")},
                                                           {QStringLiteral("configurations"), QJsonArray{}}}));
    QString error;
    CHECK(PrepareRestirConfiguration(candidate,
                                     ROOT_GRAPH,
                                     library,
                                     QStringLiteral("RestirDi"),
                                     error,
                                     templates.path()) == RenderGraphDocumentStatus::NotFound);
    CHECK(error.contains(missing) == true);
    CHECK(document.GetDraft(QStringLiteral("main.lushader.json")) == beforeManifest);
    CHECK(document.GetDraft(library).isEmpty() == true);
}

TEST_CASE("Nested template shader directories are prepared before saved graph references change",
          "[editor][render-graph][restir-library][nested-save]")
{
    const bool isLinkedDirectory = GENERATE(false, true);
    QTemporaryDir project;
    QTemporaryDir outside;
    RendererWorkspace workspace({});
    workspace.SetProject(project.path(), 1);
    workspace.SetLivePreview(false);
    CustomizeTemplateBase(workspace);
    RenderGraphDocument& document = workspace.GetDocument();
    const QString package = document.GetPackageRoot();
    const QString manifest = QStringLiteral("main.lushader.json");
    QFile savedManifest(QDir(package).filePath(manifest));
    REQUIRE(savedManifest.open(QIODevice::ReadOnly) == true);
    const QByteArray beforeManifest = savedManifest.readAll();
    savedManifest.close();
    QString error;
    REQUIRE(document.ApplyRestirTemplate(ROOT_GRAPH, QStringLiteral("RestirDi"), error) ==
            RenderGraphDocumentStatus::Ok);
    const QString parent = QDir(package).filePath(QStringLiteral("restir_di"));
    if (isLinkedDirectory == true)
    {
        REQUIRE(CreateTestSymbolicLink(outside.path(), parent) == true);
    }
    else
    {
        QFile blocker(parent);
        REQUIRE(blocker.open(QIODevice::WriteOnly | QIODevice::NewOnly) == true);
        blocker.close();
    }
    QStringList saved;
    const RenderGraphDocumentStatus expected =
        isLinkedDirectory == true ? RenderGraphDocumentStatus::Conflict : RenderGraphDocumentStatus::WriteFailed;
    CHECK(document.Save(saved) == expected);
    CHECK(saved.isEmpty() == true);
    CHECK(document.GetSaved(manifest) == beforeManifest);
    REQUIRE(savedManifest.open(QIODevice::ReadOnly) == true);
    CHECK(savedManifest.readAll() == beforeManifest);
    savedManifest.close();
    CHECK(document.IsDirty() == true);
    CHECK(QFileInfo::exists(QDir(package).filePath(QStringLiteral("RestirDi.lurender.json"))) == false);
    CHECK(QDir(outside.path()).entryList(QDir::NoDotAndDotDot | QDir::AllEntries).isEmpty() == true);
#if defined(Q_OS_WIN)
    if (isLinkedDirectory == true)
    {
        REQUIRE(QDir().rmdir(parent) == true);
    }
    else
#endif
    {
        REQUIRE(QFile::remove(parent) == true);
    }
    REQUIRE(document.Save(saved) == RenderGraphDocumentStatus::Ok);
    CHECK(QFileInfo::exists(QDir(parent).filePath(QStringLiteral("main_shaders/miss.lusl"))) == true);
    RenderGraphDocument reloaded;
    REQUIRE(reloaded.Load(package, ROOT_GRAPH) == RenderGraphDocumentStatus::Ok);
    for (const QString& file : document.GetFiles())
    {
        INFO(file.toStdString());
        CHECK(reloaded.GetDraft(file) == document.GetDraft(file));
    }
}

TEST_CASE("Template program budget approval is bounded and transactional", "[editor][render-graph][template-budget]")
{
    const QString identity = GENERATE(QStringLiteral("restir-di"),
                                      QStringLiteral("visibility-buffer"),
                                      QStringLiteral("opaque-material-resolve"),
                                      QStringLiteral("visibility-secondary-rays"));
    QTemporaryDir project;
    RendererWorkspace workspace({});
    workspace.SetProject(project.path(), 1);
    tests::SetTemplateAuthoringProfiles(workspace.GetDocument());
    workspace.SetLivePreview(false);
    RenderGraphDocument& document = workspace.GetDocument();
    const QString manifestFile = QStringLiteral("main.lushader.json");
    QJsonObject manifest = QJsonDocument::fromJson(document.GetDraft(manifestFile)).object();
    QJsonObject budgets = manifest.value(QStringLiteral("budgets")).toObject();
    budgets.insert(QStringLiteral("programs"), 4);
    manifest.insert(QStringLiteral("budgets"), budgets);
    REQUIRE(document.SetText(manifestFile, EncodeCanonicalJson(manifest)) == RenderGraphDocumentStatus::Ok);
    const QByteArray beforeManifest = document.GetDraft(manifestFile);
    const QByteArray beforeRoot = document.GetDraft(ROOT_GRAPH);
    const QStringList beforeFiles = document.GetFiles();
    QString error;
    RenderGraphTemplateBudgetIncrease budget;
    CHECK(document.ApplyConfigurationTemplate(ROOT_GRAPH, QStringLiteral("Lighting"), identity, error, {}, &budget) !=
          RenderGraphDocumentStatus::Ok);
    CHECK(budget.CurrentPrograms == 4);
    REQUIRE(budget.RequiredPrograms > budget.CurrentPrograms);
    const int32 requiredPrograms = budget.RequiredPrograms;
    budget.ApprovedPrograms = requiredPrograms - 1;
    CHECK(document.ApplyConfigurationTemplate(ROOT_GRAPH, QStringLiteral("Lighting"), identity, error, {}, &budget) !=
          RenderGraphDocumentStatus::Ok);
    CHECK(document.GetDraft(manifestFile) == beforeManifest);
    CHECK(document.GetDraft(ROOT_GRAPH) == beforeRoot);
    CHECK(document.GetFiles() == beforeFiles);
    budget.ApprovedPrograms = requiredPrograms;
    SECTION("Approved import and budget share undo and redo")
    {
        REQUIRE(
            document.ApplyConfigurationTemplate(ROOT_GRAPH, QStringLiteral("Lighting"), identity, error, {}, &budget) ==
            RenderGraphDocumentStatus::Ok);
        const QByteArray afterManifest = document.GetDraft(manifestFile);
        const QJsonObject after = QJsonDocument::fromJson(afterManifest).object();
        // Unchanged defaults retain their pre-existing template upgrade policy.
        const QJsonObject afterBudgets = after.value(QStringLiteral("budgets")).toObject();
        CHECK(afterBudgets.value(QStringLiteral("programs")).toInt() == requiredPrograms);
        CHECK(after.value(QStringLiteral("programs")).toArray().size() == requiredPrograms);
        CHECK(budget.RequiredPrograms == 0);
        CHECK(QFileInfo::exists(QDir(document.GetPackageRoot()).filePath(QStringLiteral("Lighting.lurender.json"))) ==
              false);
        REQUIRE(document.Undo() == true);
        CHECK(document.GetDraft(manifestFile) == beforeManifest);
        CHECK(document.GetDraft(ROOT_GRAPH) == beforeRoot);
        CHECK(document.GetFiles() == beforeFiles);
        REQUIRE(document.Redo() == true);
        CHECK(document.GetDraft(manifestFile) == afterManifest);
    }
    SECTION("Later conflicts discard the approved budget increase")
    {
        QJsonObject conflicting = manifest;
        if (identity != QStringLiteral("visibility-buffer"))
        {
            QJsonArray techniques = conflicting.value(QStringLiteral("techniques")).toArray();
            techniques.append(
                QJsonObject{{QStringLiteral("id"), QStringLiteral("RendererTriangles.RayTracing")},
                            {QStringLiteral("scene_interface"), QJsonObject{{QStringLiteral("version"), 2}}}});
            conflicting.insert(QStringLiteral("techniques"), techniques);
        }
        else
        {
            // A nonempty destination fails before committing any approved increase.
            budget.RequiredPrograms = requiredPrograms;
            CHECK(document.ApplyConfigurationTemplate(QStringLiteral("rasterize.lurender.json"),
                                                      QStringLiteral("ColorAndDepth"),
                                                      identity,
                                                      error,
                                                      {},
                                                      &budget) != RenderGraphDocumentStatus::Ok);
            CHECK(budget.RequiredPrograms == 0);
            CHECK(document.GetDraft(manifestFile) == beforeManifest);
            CHECK(document.GetFiles() == beforeFiles);
            return;
        }
        REQUIRE(document.SetText(manifestFile, EncodeCanonicalJson(conflicting)) == RenderGraphDocumentStatus::Ok);
        const QByteArray beforeConflict = document.GetDraft(manifestFile);
        CHECK(
            document.ApplyConfigurationTemplate(ROOT_GRAPH, QStringLiteral("Lighting"), identity, error, {}, &budget) !=
            RenderGraphDocumentStatus::Ok);
        CHECK(document.GetDraft(manifestFile) == beforeConflict);
        CHECK(document.GetDraft(ROOT_GRAPH) == beforeRoot);
        CHECK(document.GetFiles() == beforeFiles);
    }
}

TEST_CASE("Template imports derive target artifacts instead of reading a legacy artifact budget",
          "[editor][render-graph][template-budget]")
{
    // budgets.artifacts used to duplicate programs times profiles; a stale value below that product failed
    // the build after a template import. Import now ignores and removes it.
    const QString identity = GENERATE(QStringLiteral("restir-di"), QStringLiteral("polygonal-light-sampling"));
    constexpr int32 GENEROUS_PROGRAMS = 64;
    constexpr int32 STALE_ARTIFACTS = 2;
    QTemporaryDir project;
    RendererWorkspace workspace({});
    workspace.SetProject(project.path(), 1);
    tests::SetTemplateAuthoringProfiles(workspace.GetDocument());
    workspace.SetLivePreview(false);
    RenderGraphDocument& document = workspace.GetDocument();
    const QString manifestFile = QStringLiteral("main.lushader.json");
    QJsonObject manifest = QJsonDocument::fromJson(document.GetDraft(manifestFile)).object();
    QJsonObject budgets = manifest.value(QStringLiteral("budgets")).toObject();
    budgets.insert(QStringLiteral("programs"), GENEROUS_PROGRAMS);
    budgets.insert(QStringLiteral("artifacts"), STALE_ARTIFACTS);
    budgets.insert(QStringLiteral("pipelines"), STALE_ARTIFACTS);
    manifest.insert(QStringLiteral("budgets"), budgets);
    REQUIRE(document.SetText(manifestFile, EncodeCanonicalJson(manifest)) == RenderGraphDocumentStatus::Ok);
    const QByteArray beforeManifest = document.GetDraft(manifestFile);
    QString error;
    RenderGraphTemplateBudgetIncrease budget;
    REQUIRE(document.ApplyConfigurationTemplate(ROOT_GRAPH, QStringLiteral("Lighting"), identity, error, {}, &budget) ==
            RenderGraphDocumentStatus::Ok);
    CHECK(error.isEmpty() == true);
    CHECK(budget.RequiredPrograms == 0);
    const QJsonObject afterBudgets =
        QJsonDocument::fromJson(document.GetDraft(manifestFile)).object().value(QStringLiteral("budgets")).toObject();
    CHECK(afterBudgets.value(QStringLiteral("programs")).toInt() == GENEROUS_PROGRAMS);
    CHECK(afterBudgets.contains(QStringLiteral("artifacts")) == false);
    CHECK(afterBudgets.contains(QStringLiteral("pipelines")) == false);
    REQUIRE(document.Undo() == true);
    CHECK(document.GetDraft(manifestFile) == beforeManifest);
}

TEST_CASE("Template program budgets cannot approve past the supported artifact ceiling",
          "[editor][render-graph][template-budget]")
{
    constexpr int32 PROFILE_COUNT = 2;
    const int32 requiredPrograms = static_cast<int32>(MAX_SHADER_ARTIFACTS / PROFILE_COUNT) + 1;
    QJsonObject manifest{{QStringLiteral("profiles"), QJsonArray{QStringLiteral("metal"), QStringLiteral("wgsl")}},
                         {QStringLiteral("budgets"),
                          QJsonObject{{QStringLiteral("configurations"), 8}, {QStringLiteral("programs"), 8}}}};
    const QJsonObject before = manifest;
    RenderGraphTemplateBudgetIncrease budget;
    budget.ApprovedPrograms = requiredPrograms;
    QString error;
    CHECK(EnsureTemplateProgramBudget(manifest, requiredPrograms, QStringLiteral("Large"), error, &budget) == false);
    CHECK(error.contains(QStringLiteral("supported limit of %1 target artifacts").arg(MAX_SHADER_ARTIFACTS)) == true);
    CHECK(error.contains(QStringLiteral("Remove Unused Shaders")) == true);
    CHECK(error.contains(QStringLiteral("Delete Subgraph and Library")) == true);
    CHECK(budget.RequiredPrograms == 0);
    CHECK(manifest == before);
}

TEST_CASE("Canvas template picker confirms a shader program budget increase", "[editor][render-graph][template-budget]")
{
    const bool shouldApprove = GENERATE(false, true);
    QTemporaryDir project;
    QWidget properties;
    RendererWorkspace workspace({});
    workspace.SetProject(project.path(), 1);
    tests::SetTemplateAuthoringProfiles(workspace.GetDocument());
    workspace.SetLivePreview(false);
    QWidget* inspector = workspace.TakeInspectorPanel(&properties);
    inspector->hide();
    properties.hide();
    workspace.show();
    RenderGraphDocument& document = workspace.GetDocument();
    const QString manifestFile = QStringLiteral("main.lushader.json");
    QJsonObject manifest = QJsonDocument::fromJson(document.GetDraft(manifestFile)).object();
    QJsonObject budgets = manifest.value(QStringLiteral("budgets")).toObject();
    budgets.insert(QStringLiteral("programs"), 16);
    manifest.insert(QStringLiteral("budgets"), budgets);
    QJsonArray programs = manifest.value(QStringLiteral("programs")).toArray();
    while (programs.size() < 12)
    {
        QJsonObject program = programs.first().toObject();
        program.insert(QStringLiteral("id"), QStringLiteral("Custom%1").arg(programs.size()));
        programs.append(program);
    }
    manifest.insert(QStringLiteral("programs"), programs);
    REQUIRE(document.SetText(manifestFile, EncodeCanonicalJson(manifest)) == RenderGraphDocumentStatus::Ok);
    const QByteArray beforeManifest = document.GetDraft(manifestFile);
    const QByteArray beforeRoot = document.GetDraft(ROOT_GRAPH);
    const QStringList beforeFiles = document.GetFiles();
    QTimer::singleShot(0, &workspace, [&workspace, shouldApprove]() {
        QMenu* menuOrNull = qobject_cast<QMenu*>(QApplication::activePopupWidget());
        REQUIRE(menuOrNull != nullptr);
        QAction* actionOrNull =
            menuOrNull->findChild<QAction*>(QStringLiteral("renderGraphApplyConfigurationTemplate"));
        REQUIRE(actionOrNull != nullptr);
        menuOrNull->close();
        QTimer::singleShot(0, &workspace, [&workspace, shouldApprove]() {
            QDialog* dialogOrNull = qobject_cast<QDialog*>(QApplication::activeModalWidget());
            REQUIRE(dialogOrNull != nullptr);
            QComboBox* choiceOrNull =
                dialogOrNull->findChild<QComboBox*>(QStringLiteral("renderGraphConfigurationTemplate"));
            REQUIRE(choiceOrNull != nullptr);
            choiceOrNull->setCurrentIndex(choiceOrNull->findData(QStringLiteral("visibility-secondary-rays")));
            QTimer::singleShot(0, &workspace, [shouldApprove]() {
                QMessageBox* confirmationOrNull = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
                REQUIRE(confirmationOrNull != nullptr);
                CHECK(confirmationOrNull->objectName() == QStringLiteral("renderGraphTemplateBudgetConfirmation"));
                CHECK(confirmationOrNull->text().contains(QStringLiteral("from 16 to 17")) == true);
                CHECK(confirmationOrNull->defaultButton() == confirmationOrNull->button(QMessageBox::Cancel));
                if (shouldApprove == true)
                {
                    for (QAbstractButton* button : confirmationOrNull->buttons())
                    {
                        if (confirmationOrNull->buttonRole(button) == QMessageBox::AcceptRole)
                        {
                            button->click();
                            return;
                        }
                    }
                    FAIL("Increase and apply button is missing");
                }
                else
                {
                    confirmationOrNull->button(QMessageBox::Cancel)->click();
                }
            });
            QDialogButtonBox* buttonsOrNull = dialogOrNull->findChild<QDialogButtonBox*>();
            REQUIRE(buttonsOrNull != nullptr);
            buttonsOrNull->button(QDialogButtonBox::Apply)->click();
            CHECK(dialogOrNull->isVisible() == (shouldApprove == false));
            dialogOrNull->reject();
        });
        actionOrNull->trigger();
    });
    RenderGraphCanvas& canvas = workspace.GetCanvas();
    const QPoint position = PrepareBlankCanvasPoint(canvas);
    QContextMenuEvent context(QContextMenuEvent::Mouse, position, canvas.viewport()->mapToGlobal(position));
    QApplication::sendEvent(canvas.viewport(), &context);
    CHECK(inspector->isVisible() == false);
    if (shouldApprove == true)
    {
        const QByteArray afterManifest = document.GetDraft(manifestFile);
        CHECK(QJsonDocument::fromJson(afterManifest)
                  .object()
                  .value(QStringLiteral("budgets"))
                  .toObject()
                  .value(QStringLiteral("programs"))
                  .toInt() == 17);
        workspace.Undo();
        CHECK(document.GetDraft(manifestFile) == beforeManifest);
        CHECK(document.GetDraft(ROOT_GRAPH) == beforeRoot);
        CHECK(document.GetFiles() == beforeFiles);
        workspace.Redo();
        CHECK(document.GetDraft(manifestFile) == afterManifest);
    }
    else
    {
        CHECK(document.GetDraft(manifestFile) == beforeManifest);
        CHECK(document.GetDraft(ROOT_GRAPH) == beforeRoot);
        CHECK(document.GetFiles() == beforeFiles);
    }
}

namespace
{
const QString COMPUTE_TEMPLATE = QStringLiteral("compute-ray-tracing");
const QString COMPUTE_MANIFEST = QStringLiteral("main.lushader.json");

QJsonObject FindRayTechnique(const QByteArray& manifest)
{
    for (const QJsonValueConstRef value :
         QJsonDocument::fromJson(manifest).object().value(QStringLiteral("techniques")).toArray())
    {
        if (value.toObject().value(QStringLiteral("id")) == QStringLiteral("RendererTriangles.RayTracing"))
        {
            return value.toObject();
        }
    }
    return {};
}

// Replace the root's raster Subgraph with the inserted one: same scene, view and color wiring.
void ReplaceRasterSubgraph(RenderGraphDocument& inoutDocument, const QString& subgraph)
{
    QJsonObject root;
    REQUIRE(inoutDocument.GetGraph(ROOT_GRAPH, root) == true);
    QJsonArray configurations = root.value(QStringLiteral("configurations")).toArray();
    QJsonObject parent = configurations.first().toObject();
    QJsonArray nodes;
    for (const QJsonValueConstRef value : parent.value(QStringLiteral("nodes")).toArray())
    {
        if (value.toObject().value(QStringLiteral("id")) != QStringLiteral("raster"))
        {
            nodes.append(value);
        }
    }
    QJsonArray edges;
    for (const QJsonValueConstRef value : parent.value(QStringLiteral("edges")).toArray())
    {
        QJsonObject edge = value.toObject();
        if (edge.value(QStringLiteral("to")) == QStringLiteral("raster.depth") ||
            edge.value(QStringLiteral("to")) == QStringLiteral("raster.bakedLighting"))
        {
            continue;
        }
        for (const QString& end : {QStringLiteral("from"), QStringLiteral("to")})
        {
            edge.insert(end,
                        edge.value(end).toString().replace(QStringLiteral("raster."), subgraph + QLatin1Char('.')));
        }
        edges.append(edge);
    }
    parent.insert(QStringLiteral("nodes"), nodes);
    parent.insert(QStringLiteral("edges"), edges);
    configurations.replace(0, parent);
    root.insert(QStringLiteral("configurations"), configurations);
    REQUIRE(inoutDocument.SetText(ROOT_GRAPH, EncodeCanonicalJson(root)) == RenderGraphDocumentStatus::Ok);
}

// Choose a template in File -> New Render Graph and wait for its creation job.
void CreateGraphFromPicker(RendererWorkspace& inoutWorkspace, const QString& identity)
{
    RequirePickerProfile(identity);
    QSignalSpy finished(&inoutWorkspace, &RendererWorkspace::JobFinished);
    QTimer::singleShot(0, &inoutWorkspace, [identity]() {
        QDialog* dialogOrNull = qobject_cast<QDialog*>(QApplication::activeModalWidget());
        REQUIRE(dialogOrNull != nullptr);
        QComboBox* templateOrNull = dialogOrNull->findChild<QComboBox*>(QStringLiteral("newRenderGraphTemplate"));
        REQUIRE(templateOrNull != nullptr);
        const int32 selected = templateOrNull->findData(identity);
        REQUIRE(selected >= 0);
        templateOrNull->setCurrentIndex(selected);
        dialogOrNull->accept();
    });
    REQUIRE(inoutWorkspace.PromptNewGraph() == true);
    REQUIRE(finished.wait(TEMPLATE_JOB_TIMEOUT_MILLISECONDS) == true);
    INFO(inoutWorkspace.GetStatusText().toStdString());
    REQUIRE(inoutWorkspace.GetStatusText().startsWith(QStringLiteral("Created ")) == true);
}

void RequireValidation(RendererWorkspace& inoutWorkspace)
{
    QSignalSpy finished(&inoutWorkspace, &RendererWorkspace::JobFinished);
    REQUIRE(inoutWorkspace.Validate() == true);
    REQUIRE(finished.wait(TEMPLATE_JOB_TIMEOUT_MILLISECONDS) == true);
    INFO(inoutWorkspace.GetLastResult().Message.toStdString());
    CHECK(inoutWorkspace.GetLastResult().IsSuccessful == true);
}
} // namespace

TEST_CASE("Simple triangle-loop configuration imports one kernel and numbers around edits",
          "[editor][render-graph][simple-compute-template]")
{
    QTemporaryDir project;
    RendererWorkspace workspace({FindTemplatePython(), {}, QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT)});
    workspace.SetProject(project.path(), 1);
    workspace.SetLivePreview(false);
    CustomizeTemplateBase(workspace);
    RenderGraphDocument& document = workspace.GetDocument();
    const QString identity = QStringLiteral("simple-compute-ray-tracing");
    const QString source = QStringLiteral("simple_compute_ray_tracing/main_shaders/trace.lusl");
    const QByteArray beforeRoot = document.GetDraft(ROOT_GRAPH);
    const QByteArray beforeManifest = document.GetDraft(COMPUTE_MANIFEST);
    const QStringList beforeFiles = document.GetFiles();
    REQUIRE(workspace.ApplyConfigurationTemplate(QStringLiteral("Simple"), identity) == true);
    const QByteArray library = document.GetDraft(QStringLiteral("Simple.lurender.json"));
    CHECK(library.contains("SimpleComputeRayTrace") == true);
    CHECK(library.contains("Buffer") == false);
    CHECK(document.GetDraft(source).contains("TryIntersectTriangle") == true);
    const QByteArray afterManifest = document.GetDraft(COMPUTE_MANIFEST);
    workspace.Undo();
    CHECK(document.GetDraft(ROOT_GRAPH) == beforeRoot);
    CHECK(document.GetDraft(COMPUTE_MANIFEST) == beforeManifest);
    CHECK(document.GetFiles() == beforeFiles);
    workspace.Redo();
    CHECK(document.GetDraft(COMPUTE_MANIFEST) == afterManifest);
    REQUIRE(document.SetText(source, document.GetDraft(source) + "\n// Authored edit\n") ==
            RenderGraphDocumentStatus::Ok);
    const QByteArray editedSource = document.GetDraft(source);
    const QStringList existingFiles = document.GetFiles();
    QString error;
    constexpr int32 APPROVED_PROGRAMS = 64;
    RenderGraphTemplateBudgetIncrease budget;
    budget.ApprovedPrograms = APPROVED_PROGRAMS;
    QString notice;
    REQUIRE(
        document
            .ApplyConfigurationTemplate(ROOT_GRAPH, QStringLiteral("Another"), identity, error, {}, &budget, &notice) ==
        RenderGraphDocumentStatus::Ok);
    CHECK(document.GetDraft(source) == editedSource);
    for (const QString& file : existingFiles)
    {
        if (file != COMPUTE_MANIFEST && file != ROOT_GRAPH)
        {
            INFO(file.toStdString());
            CHECK(document.GetDraft(file).isEmpty() == false);
        }
    }
    CHECK(document.GetDraft(QStringLiteral("simple_compute_ray_tracing_2/main_shaders/trace.lusl"))
              .contains("TryIntersectTriangle") == true);
    CHECK(document.GetDraft(QStringLiteral("Another.lurender.json")).contains("SimpleComputeRay2Trace") == true);
    CHECK(notice.contains(QStringLiteral("simple_compute_ray_tracing_2/")) == true);
}

TEST_CASE("Compute ray-tracing template is created from the editor picker", "[editor][render-graph][compute-template]")
{
    QTemporaryDir project;
    REQUIRE(project.isValid() == true);
    RendererWorkspace workspace({FindTemplatePython(), {}, QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT)});
    workspace.SetProject(project.path(), 1);
    workspace.SetLivePreview(false);
    workspace.show();
    CreateGraphFromPicker(workspace, COMPUTE_TEMPLATE);
    RenderGraphDocument& document = workspace.GetDocument();
    const QByteArray library = document.GetDraft(QStringLiteral("library.lurender.json"));
    CHECK(library.contains("ComputePipeline") == true);
    CHECK(library.contains("RayTracingPipeline") == false);
    CHECK(library.contains("bytes_per_pixel") == true);
    CHECK(document.GetDraft(ROOT_GRAPH).contains("Accumulate") == true);
    // The record layout is the engine's primary_hit_record.slang; the package keeps its random dimensions.
    CHECK(
        document.GetDraft(QStringLiteral("main_shaders/hit_record.luslh")).contains("PRIMARY_RANDOM_DIMENSION_FIRST") ==
        true);
    CHECK(document.GetDraft(QStringLiteral("main_shaders/primary.lusl")).contains("TraceAndStorePrimaryHit") == true);
    const QJsonObject technique = FindRayTechnique(document.GetDraft(COMPUTE_MANIFEST));
    // Node-owned scene compute passes need no default callbacks.
    CHECK(technique.contains(QStringLiteral("ray_generation")) == false);
    CHECK(technique.value(QStringLiteral("scene_interface")).toObject().value(QStringLiteral("version")).toInt() == 1);
    RequireValidation(workspace);
}

TEST_CASE("Compute ray-tracing configuration inserts on the root canvas and validates",
          "[editor][render-graph][compute-configuration]")
{
    QTemporaryDir project;
    RendererWorkspace workspace({FindTemplatePython(), {}, QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT)});
    workspace.SetProject(project.path(), 1);
    workspace.SetLivePreview(false);
    CustomizeTemplateBase(workspace);
    RenderGraphDocument& document = workspace.GetDocument();
    const QString library = QStringLiteral("Lighting.lurender.json");
    const QByteArray beforeRoot = document.GetDraft(ROOT_GRAPH);
    const QByteArray beforeManifest = document.GetDraft(COMPUTE_MANIFEST);
    const QStringList beforeFiles = document.GetFiles();
    REQUIRE(workspace.ApplyConfigurationTemplate(QStringLiteral("Lighting"), COMPUTE_TEMPLATE) == true);
    CHECK(document.GetDraft(ROOT_GRAPH).contains("Lighting.lurender.json") == true);
    CHECK(document.GetDraft(library).contains("ComputeRayPrimary") == true);
    CHECK(document.GetDraft(library).contains("ComputeRayShade") == true);
    // Both kernels arrive with the hit record header they include.
    for (const QString& source : {QStringLiteral("compute_ray_tracing/main_shaders/primary.lusl"),
                                  QStringLiteral("compute_ray_tracing/main_shaders/shade.lusl"),
                                  QStringLiteral("compute_ray_tracing/main_shaders/hit_record.luslh")})
    {
        INFO(source.toStdString());
        CHECK(document.GetDraft(source).isEmpty() == false);
    }
    const QJsonObject interface =
        FindRayTechnique(document.GetDraft(COMPUTE_MANIFEST)).value(QStringLiteral("scene_interface")).toObject();
    CHECK(interface.value(QStringLiteral("version")).toInt() == 1);
    CHECK(interface.value(QStringLiteral("surface_queries")).toInt() >= 1);
    CHECK(interface.value(QStringLiteral("visibility_queries")).toInt() >= 1);
    const QByteArray afterRoot = document.GetDraft(ROOT_GRAPH);
    const QByteArray afterManifest = document.GetDraft(COMPUTE_MANIFEST);
    workspace.Undo();
    CHECK(document.GetDraft(ROOT_GRAPH) == beforeRoot);
    CHECK(document.GetDraft(COMPUTE_MANIFEST) == beforeManifest);
    CHECK(document.GetFiles() == beforeFiles);
    workspace.Redo();
    CHECK(document.GetDraft(ROOT_GRAPH) == afterRoot);
    CHECK(document.GetDraft(COMPUTE_MANIFEST) == afterManifest);
    QString error;
    CHECK(document.ApplyConfigurationTemplate(ROOT_GRAPH, QStringLiteral("Lighting"), COMPUTE_TEMPLATE, error) ==
          RenderGraphDocumentStatus::Conflict);
    CHECK(document.GetDraft(ROOT_GRAPH) == afterRoot);

    ReplaceRasterSubgraph(document, QStringLiteral("Lighting"));
    REQUIRE(workspace.Save() == true);
    RequireValidation(workspace);
}

TEST_CASE("Veach and Guibas MIS template is created from the editor picker with three compared outputs",
          "[editor][render-graph][veach-guibas-template]")
{
    QTemporaryDir project;
    REQUIRE(project.isValid() == true);
    RendererWorkspace workspace({FindTemplatePython(), {}, QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT)});
    workspace.SetProject(project.path(), 1);
    workspace.SetLivePreview(false);
    workspace.show();
    CreateGraphFromPicker(workspace, QStringLiteral("veach-guibas-mis"));
    RenderGraphDocument& document = workspace.GetDocument();
    const QByteArray library = document.GetDraft(QStringLiteral("library.lurender.json"));
    for (const char* program : {"ShadeMultipleImportance", "ShadeLightSampling", "ShadeBsdfSampling"})
    {
        INFO(program);
        CHECK(library.contains(program) == true);
    }
    const QByteArray root = document.GetDraft(ROOT_GRAPH);
    // MIS is exported first, so the viewport shows it by default; each strategy accumulates separately.
    CHECK(root.indexOf("\"output\"") < root.indexOf("\"lightSamplingOutput\""));
    CHECK(root.count("\"Accumulate\"") == 3);
    CHECK(root.count("\"Export\"") == 3);
    CHECK(document.GetDraft(QStringLiteral("main_shaders/multiple_importance.luslh")).contains("ComputeMisWeight") ==
          true);
    CHECK(document.GetDraft(COMPUTE_MANIFEST).contains("MIS_HEURISTIC") == true);
    RequireValidation(workspace);
}

TEST_CASE("Veach and Guibas MIS configuration imports its shade passes and settings on the root canvas",
          "[editor][render-graph][veach-guibas-configuration]")
{
    QTemporaryDir project;
    RendererWorkspace workspace({FindTemplatePython(), {}, QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT)});
    workspace.SetProject(project.path(), 1);
    workspace.SetLivePreview(false);
    CustomizeTemplateBase(workspace);
    RenderGraphDocument& document = workspace.GetDocument();
    const QString identity = QStringLiteral("veach-guibas-mis");
    const QByteArray beforeRoot = document.GetDraft(ROOT_GRAPH);
    const QByteArray beforeManifest = document.GetDraft(COMPUTE_MANIFEST);
    const QStringList beforeFiles = document.GetFiles();
    REQUIRE(workspace.ApplyConfigurationTemplate(QStringLiteral("Mis"), identity) == true);
    const QByteArray library = document.GetDraft(QStringLiteral("Mis.lurender.json"));
    for (const char* program : {"VeachMisPrimary",
                                "VeachMisShadeMultipleImportance",
                                "VeachMisShadeLightSampling",
                                "VeachMisShadeBsdfSampling"})
    {
        INFO(program);
        CHECK(library.contains(program) == true);
    }
    CHECK(library.contains("lightSampling") == true);
    CHECK(library.contains("bsdfSampling") == true);
    for (const QString& source : {QStringLiteral("veach_guibas_mis/main_shaders/primary.lusl"),
                                  QStringLiteral("veach_guibas_mis/main_shaders/shade.lusl"),
                                  QStringLiteral("veach_guibas_mis/main_shaders/hit_record.luslh"),
                                  QStringLiteral("veach_guibas_mis/main_shaders/multiple_importance.luslh")})
    {
        INFO(source.toStdString());
        CHECK(document.GetDraft(source).isEmpty() == false);
    }
    const QByteArray afterManifest = document.GetDraft(COMPUTE_MANIFEST);
    for (const char* setting : {"MIS_HEURISTIC", "MIS_POWER_EXPONENT", "MIS_CUTOFF_THRESHOLD"})
    {
        INFO(setting);
        CHECK(afterManifest.contains(setting) == true);
    }
    const QByteArray afterRoot = document.GetDraft(ROOT_GRAPH);
    workspace.Undo();
    CHECK(document.GetDraft(ROOT_GRAPH) == beforeRoot);
    CHECK(document.GetDraft(COMPUTE_MANIFEST) == beforeManifest);
    CHECK(document.GetFiles() == beforeFiles);
    workspace.Redo();
    CHECK(document.GetDraft(ROOT_GRAPH) == afterRoot);
    CHECK(document.GetDraft(COMPUTE_MANIFEST) == afterManifest);

    ReplaceRasterSubgraph(document, QStringLiteral("Mis"));
    REQUIRE(workspace.Save() == true);
    RequireValidation(workspace);
}

TEST_CASE("Steinberg PLT template is created from the editor picker with wave, geometric and coherence outputs",
          "[editor][render-graph][steinberg-plt-template]")
{
    QTemporaryDir project;
    REQUIRE(project.isValid() == true);
    RendererWorkspace workspace({FindTemplatePython(), {}, QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT)});
    workspace.SetProject(project.path(), 1);
    workspace.SetLivePreview(false);
    workspace.show();
    CreateGraphFromPicker(workspace, QStringLiteral("steinberg-plt"));
    RenderGraphDocument& document = workspace.GetDocument();
    const QByteArray library = document.GetDraft(QStringLiteral("library.lurender.json"));
    for (const char* program : {"ShadeWave", "ShadeGeometricOptics", "MeasureCoherence"})
    {
        INFO(program);
        CHECK(library.contains(program) == true);
    }
    const QByteArray root = document.GetDraft(ROOT_GRAPH);
    // The wave-optics image is exported first, so the viewport shows it by default. The coherence radius is a
    // linear measurement: it accumulates but is not tone mapped.
    CHECK(root.indexOf("\"output\"") < root.indexOf("\"geometricOutput\""));
    CHECK(root.count("\"Accumulate\"") == 3);
    CHECK(root.count("\"ToneMap\"") == 2);
    CHECK(root.count("\"Export\"") == 3);
    CHECK(document.GetDraft(QStringLiteral("main_shaders/grating.luslh")).contains("EvaluateBesselJ") == true);
    CHECK(document.GetDraft(COMPUTE_MANIFEST).contains("PLT_GRATING_PERIOD_NANOMETERS") == true);
    RequireValidation(workspace);
}

TEST_CASE("Steinberg PLT configuration imports its passes, shader closure and settings on the root canvas",
          "[editor][render-graph][steinberg-plt-configuration]")
{
    QTemporaryDir project;
    RendererWorkspace workspace({FindTemplatePython(), {}, QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT)});
    workspace.SetProject(project.path(), 1);
    workspace.SetLivePreview(false);
    CustomizeTemplateBase(workspace);
    RenderGraphDocument& document = workspace.GetDocument();
    REQUIRE(workspace.ApplyConfigurationTemplate(QStringLiteral("Plt"), QStringLiteral("steinberg-plt")) == true);
    const QByteArray library = document.GetDraft(QStringLiteral("Plt.lurender.json"));
    for (const char* program : {"SteinbergPltPrimary",
                                "SteinbergPltShadeWave",
                                "SteinbergPltShadeGeometricOptics",
                                "SteinbergPltMeasureCoherence"})
    {
        INFO(program);
        CHECK(library.contains(program) == true);
    }
    // shade.slang's include closure arrives with it.
    for (const QString& source : {QStringLiteral("steinberg_plt/main_shaders/primary.lusl"),
                                  QStringLiteral("steinberg_plt/main_shaders/shade.lusl"),
                                  QStringLiteral("steinberg_plt/main_shaders/hit_record.luslh"),
                                  QStringLiteral("steinberg_plt/main_shaders/grating.luslh"),
                                  QStringLiteral("steinberg_plt/main_shaders/natural_light.luslh")})
    {
        INFO(source.toStdString());
        CHECK(document.GetDraft(source).isEmpty() == false);
    }
    const QByteArray manifest = document.GetDraft(COMPUTE_MANIFEST);
    for (const char* setting : {"PLT_GRATING_PERIOD_NANOMETERS",
                                "PLT_GRATING_AMPLITUDE_NANOMETERS",
                                "PLT_GRATING_ROUGHNESS_MAXIMUM",
                                "PLT_POINT_SOURCE_RADIUS_MILLIMETERS",
                                "PLT_DIRECTIONAL_SOURCE_ANGULAR_RADIUS",
                                "PLT_COHERENCE_WAVELENGTH_NANOMETERS",
                                "PLT_COHERENCE_DISPLAY_MICROMETERS"})
    {
        INFO(setting);
        CHECK(manifest.contains(setting) == true);
    }
    ReplaceRasterSubgraph(document, QStringLiteral("Plt"));
    REQUIRE(workspace.Save() == true);
    RequireValidation(workspace);
}

TEST_CASE("Steinberg physical-optics template is created from the editor picker with wave, radiometric and "
          "coherence outputs",
          "[editor][render-graph][steinberg-physical-optics-template]")
{
    QTemporaryDir project;
    REQUIRE(project.isValid() == true);
    RendererWorkspace workspace({FindTemplatePython(), {}, QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT)});
    workspace.SetProject(project.path(), 1);
    workspace.SetLivePreview(false);
    workspace.show();
    CreateGraphFromPicker(workspace, QStringLiteral("steinberg-physical-optics"));
    RenderGraphDocument& document = workspace.GetDocument();
    const QByteArray library = document.GetDraft(QStringLiteral("library.lurender.json"));
    for (const char* program : {"ShadeWave", "ShadeRadiometric", "MeasureCoherence"})
    {
        INFO(program);
        CHECK(library.contains(program) == true);
    }
    const QByteArray root = document.GetDraft(ROOT_GRAPH);
    // The wave-optics image is exported first, so the viewport shows it by default. The coherence length is a
    // linear measurement: it accumulates but is not tone mapped.
    CHECK(root.indexOf("\"output\"") < root.indexOf("\"radiometricOutput\""));
    CHECK(root.count("\"Accumulate\"") == 3);
    CHECK(root.count("\"ToneMap\"") == 2);
    CHECK(root.count("\"Export\"") == 3);
    CHECK(document.GetDraft(QStringLiteral("main_shaders/wave_optics.luslh")).contains("ScatterBeam") == true);
    CHECK(document.GetDraft(COMPUTE_MANIFEST).contains("PO_RADIATOR_AREA_SQUARE_MILLIMETERS") == true);
    RequireValidation(workspace);
}

TEST_CASE("Wave tracing template is created from the editor picker with wave, geometric and "
          "transmission outputs",
          "[editor][render-graph][wave-tracing-template]")
{
    QTemporaryDir project;
    REQUIRE(project.isValid() == true);
    RendererWorkspace workspace({FindTemplatePython(), {}, QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT)});
    workspace.SetProject(project.path(), 1);
    workspace.SetLivePreview(false);
    workspace.show();
    CreateGraphFromPicker(workspace, QStringLiteral("wave-tracing"));
    RenderGraphDocument& document = workspace.GetDocument();
    const QByteArray library = document.GetDraft(QStringLiteral("library.lurender.json"));
    for (const char* program : {"ShadeWave", "ShadeGeometric", "MeasureTransmission"})
    {
        INFO(program);
        CHECK(library.contains(program) == true);
    }
    const QByteArray root = document.GetDraft(ROOT_GRAPH);
    // The wave-optics image is exported first, so the viewport shows it by default. The transmission is a
    // linear measurement: it accumulates but is not tone mapped.
    CHECK(root.indexOf("\"output\"") < root.indexOf("\"geometricOutput\""));
    CHECK(root.count("\"Accumulate\"") == 3);
    CHECK(root.count("\"ToneMap\"") == 2);
    CHECK(root.count("\"Export\"") == 3);
    // Shading connects every light through one wave chain and WT_OPTICAL_CONNECTION's operator, called directly
    // rather than through the shared EvaluateWaveChain dispatch (shade.lusl, EvaluateTemplateWaveChain). The edge
    // operators take the edge boundary, so conducting edges share their call.
    const QByteArray shade = document.GetDraft(QStringLiteral("main_shaders/shade.lusl"));
    for (const char* connection :
         {"EvaluateTemplateWaveChain", "EvaluateWaveChainConnection", "EvaluateWaveEdgeBoundaryChain"})
    {
        INFO(connection);
        CHECK(shade.contains(connection) == true);
    }
    CHECK(document.GetDraft(COMPUTE_MANIFEST).contains("WT_WAVELENGTH_NANOMETERS") == true);
    CHECK(document.GetDraft(COMPUTE_MANIFEST).contains("WT_SPECTRUM") == true);
    // Each pass cooks its own kernel, so the shade program alone stays under the 2 MiB artifact limit.
    CHECK(FindRayTechnique(document.GetDraft(COMPUTE_MANIFEST))
              .value(QStringLiteral("scene_interface"))
              .toObject()
              .value(QStringLiteral("kernel_linking"))
              .toString() == QStringLiteral("PerProgram"));
    RequireValidation(workspace);
}

TEST_CASE("Wave tracing imports transport choices with the copied shader program identities",
          "[editor][render-graph][wave-tracing-configuration]")
{
    QTemporaryDir project;
    REQUIRE(project.isValid() == true);
    RendererWorkspace workspace({FindTemplatePython(), {}, QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT)});
    workspace.SetProject(project.path(), 1);
    workspace.SetLivePreview(false);
    CustomizeTemplateBase(workspace);
    RenderGraphDocument& document = workspace.GetDocument();
    REQUIRE(workspace.ApplyConfigurationTemplate(QStringLiteral("Optics"), QStringLiteral("wave-tracing")) == true);
    QJsonObject library;
    REQUIRE(document.GetGraph(QStringLiteral("Optics.lurender.json"), library) == true);
    const QJsonObject configuration = library.value(QStringLiteral("configurations")).toArray().first().toObject();
    const QJsonObject option = configuration.value(QStringLiteral("options")).toArray().first().toObject();
    const QJsonArray variants = option.value(QStringLiteral("values")).toArray();
    const QJsonArray expected{QStringLiteral("WaveTracingShadeWave"),
                              QStringLiteral("WaveTracingShadeGeometricRgb"),
                              QStringLiteral("WaveTracingShadeSingleWavelengthWave")};
    REQUIRE(variants == expected);
    CHECK(option.value(QStringLiteral("default")) == expected.first());
    // The import switches the package's shared ray technique to one kernel per program; its other budgets stay.
    CHECK(FindRayTechnique(document.GetDraft(COMPUTE_MANIFEST))
              .value(QStringLiteral("scene_interface"))
              .toObject()
              .value(QStringLiteral("kernel_linking"))
              .toString() == QStringLiteral("PerProgram"));
    ReplaceRasterSubgraph(document, QStringLiteral("Optics"));
    REQUIRE(workspace.Save() == true);
    RequireValidation(workspace);
}

TEST_CASE("Steinberg physical-optics configuration imports its passes, shader closure and settings on the root canvas",
          "[editor][render-graph][steinberg-physical-optics-configuration]")
{
    QTemporaryDir project;
    RendererWorkspace workspace({FindTemplatePython(), {}, QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT)});
    workspace.SetProject(project.path(), 1);
    workspace.SetLivePreview(false);
    CustomizeTemplateBase(workspace);
    RenderGraphDocument& document = workspace.GetDocument();
    REQUIRE(workspace.ApplyConfigurationTemplate(QStringLiteral("Optics"),
                                                 QStringLiteral("steinberg-physical-optics")) == true);
    const QByteArray library = document.GetDraft(QStringLiteral("Optics.lurender.json"));
    for (const char* program : {"SteinbergPhysicalOpticsPrimary",
                                "SteinbergPhysicalOpticsShadeWave",
                                "SteinbergPhysicalOpticsShadeRadiometric",
                                "SteinbergPhysicalOpticsMeasureCoherence"})
    {
        INFO(program);
        CHECK(library.contains(program) == true);
    }
    // shade.slang's include closure arrives with it.
    for (const QString& source : {QStringLiteral("steinberg_physical_optics/main_shaders/primary.lusl"),
                                  QStringLiteral("steinberg_physical_optics/main_shaders/shade.lusl"),
                                  QStringLiteral("steinberg_physical_optics/main_shaders/hit_record.luslh"),
                                  QStringLiteral("steinberg_physical_optics/main_shaders/wave_optics.luslh")})
    {
        INFO(source.toStdString());
        CHECK(document.GetDraft(source).isEmpty() == false);
    }
    const QByteArray manifest = document.GetDraft(COMPUTE_MANIFEST);
    for (const char* setting : {"PO_RADIATOR_AREA_SQUARE_MILLIMETERS",
                                "PO_BEAM_SOLID_ANGLE_MICROSTERADIANS",
                                "PO_SUN_COHERENCE_MICROMETERS",
                                "PO_GRATING_PERIOD_NANOMETERS",
                                "PO_CAMERA_POLARIZER",
                                "PO_PATH_VERTICES",
                                "PO_COHERENCE_DISPLAY_MICROMETERS"})
    {
        INFO(setting);
        CHECK(manifest.contains(setting) == true);
    }
    ReplaceRasterSubgraph(document, QStringLiteral("Optics"));
    REQUIRE(workspace.Save() == true);
    RequireValidation(workspace);
}

TEST_CASE("MH template picker and canvas import expose all estimators with Properties hidden",
          "[editor][render-graph][metropolis-template]")
{
    QTemporaryDir project;
    REQUIRE(project.isValid() == true);
    QWidget properties;
    RendererWorkspace workspace({FindTemplatePython(), {}, QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT)});
    workspace.SetProject(project.path(), 1);
    workspace.SetLivePreview(false);
    QWidget* inspector = workspace.TakeInspectorPanel(&properties);
    REQUIRE(inspector != nullptr);
    inspector->hide();
    workspace.show();
    SECTION("new graph picker")
    {
        CreateGraphFromPicker(workspace, QStringLiteral("rao-blackwell-mh"));
        RenderGraphDocument& document = workspace.GetDocument();
        CHECK(document.GetDraft(ROOT_GRAPH).count("\"Accumulate\"") == 7);
        CHECK(document.GetDraft(QStringLiteral("main_shaders/chain.lusl")).contains("TryAdvanceMetropolisTour") ==
              true);
        CHECK(document.GetDraft(QStringLiteral("main_shaders/path.luslh")).contains("EvaluateMetropolisPath") == true);
        QComboBox* configurationsOrNull = workspace.findChild<QComboBox*>(QStringLiteral("renderGraphConfiguration"));
        REQUIRE(configurationsOrNull != nullptr);
        const int32 restoreConfiguration = configurationsOrNull->findText(QStringLiteral("JumpRestore"));
        REQUIRE(restoreConfiguration >= 0);
        configurationsOrNull->setCurrentIndex(restoreConfiguration);
        CHECK(workspace.GetConfiguration() == QStringLiteral("JumpRestore"));
        CHECK(inspector->isVisible() == false);
        RequireValidation(workspace);
    }
    SECTION("root canvas import")
    {
        CustomizeTemplateBase(workspace);
        workspace.resize(TEMPLATE_WORKSPACE_WIDTH, TEMPLATE_WORKSPACE_HEIGHT);
        bool hasAppliedTemplate = false;
        QString menuProblem;
        QTimer::singleShot(0, &workspace, [&workspace, &hasAppliedTemplate, &menuProblem]() {
            QMenu* menuOrNull = qobject_cast<QMenu*>(QApplication::activePopupWidget());
            if (menuOrNull == nullptr)
            {
                menuProblem = QStringLiteral("The canvas context menu did not open.");
                return;
            }
            QAction* actionOrNull =
                menuOrNull->findChild<QAction*>(QStringLiteral("renderGraphApplyConfigurationTemplate"));
            menuOrNull->close();
            if (actionOrNull == nullptr || actionOrNull->isEnabled() == false)
            {
                menuProblem = QStringLiteral("The canvas context menu did not offer an enabled template action.");
                return;
            }
            QTimer::singleShot(0, &workspace, [&hasAppliedTemplate, &menuProblem]() {
                QDialog* dialogOrNull = qobject_cast<QDialog*>(QApplication::activeModalWidget());
                if (dialogOrNull == nullptr)
                {
                    menuProblem = QStringLiteral("The template dialog did not open.");
                    return;
                }
                QComboBox* choiceOrNull =
                    dialogOrNull->findChild<QComboBox*>(QStringLiteral("renderGraphConfigurationTemplate"));
                QLineEdit* nameOrNull =
                    dialogOrNull->findChild<QLineEdit*>(QStringLiteral("renderGraphTemplateConfiguration"));
                QDialogButtonBox* buttonsOrNull = dialogOrNull->findChild<QDialogButtonBox*>();
                const int32 selected =
                    choiceOrNull == nullptr ? -1 : choiceOrNull->findData(QStringLiteral("rao-blackwell-mh"));
                if (selected < 0 || nameOrNull == nullptr || buttonsOrNull == nullptr ||
                    buttonsOrNull->button(QDialogButtonBox::Apply) == nullptr)
                {
                    menuProblem = QStringLiteral("The template dialog did not offer the MH template controls.");
                    dialogOrNull->reject();
                    return;
                }
                choiceOrNull->setCurrentIndex(selected);
                nameOrNull->setText(QStringLiteral("Metropolis"));
                buttonsOrNull->button(QDialogButtonBox::Apply)->click();
                hasAppliedTemplate = dialogOrNull->isVisible() == false;
                dialogOrNull->reject();
            });
            actionOrNull->trigger();
        });
        RenderGraphCanvas& canvas = workspace.GetCanvas();
        const QPoint position = PrepareBlankCanvasPoint(canvas);
        QContextMenuEvent event(QContextMenuEvent::Mouse, position, canvas.viewport()->mapToGlobal(position));
        QApplication::sendEvent(canvas.viewport(), &event);
        INFO(menuProblem.toStdString());
        REQUIRE(hasAppliedTemplate == true);
        CHECK(inspector->isVisible() == false);
        RenderGraphDocument& document = workspace.GetDocument();
        const QByteArray library = document.GetDraft(QStringLiteral("Metropolis.lurender.json"));
        for (const char* program : {"RaoBlackwellMhRaoBlackwell",
                                    "RaoBlackwellMhJumpRestore",
                                    "RaoBlackwellMhStandard",
                                    "RaoBlackwellMhWasteRecycling"})
            CHECK(library.contains(program) == true);
        CHECK(document.GetDraft(QStringLiteral("rao_blackwell_mh/main_shaders/path.luslh")).isEmpty() == false);
        CHECK(document.GetDraft(COMPUTE_MANIFEST).contains("MH_BURN_IN") == true);
        const QJsonObject interface =
            FindRayTechnique(document.GetDraft(COMPUTE_MANIFEST)).value(QStringLiteral("scene_interface")).toObject();
        CHECK(interface.value(QStringLiteral("surface_queries")).toInt() == 8);
        ReplaceRasterSubgraph(document, QStringLiteral("Metropolis"));
        REQUIRE(workspace.Save() == true);
        RequireValidation(workspace);
    }
}

TEST_CASE("ReSTIR GI template is created from the editor picker with its four passes and three buffers",
          "[editor][render-graph][restir-gi-template]")
{
    QTemporaryDir project;
    REQUIRE(project.isValid() == true);
    RendererWorkspace workspace({FindTemplatePython(), {}, QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT)});
    workspace.SetProject(project.path(), 1);
    workspace.SetLivePreview(false);
    workspace.show();
    CreateGraphFromPicker(workspace, QStringLiteral("restir-gi"));
    RenderGraphDocument& document = workspace.GetDocument();
    const QByteArray library = document.GetDraft(QStringLiteral("library.lurender.json"));
    for (const char* identity :
         {"samples", "temporalReservoirs", "spatialReservoirs", "Initial", "Temporal", "Spatial", "Shade"})
    {
        INFO(identity);
        CHECK(library.contains(identity) == true);
    }
    // Production has its own film/display nodes; count the declared default configuration only.
    const QByteArray root = document.GetDraft(ROOT_GRAPH);
    const QJsonObject graph = QJsonDocument::fromJson(root).object();
    const QString defaultConfiguration = graph.value(QStringLiteral("default")).toString();
    bool hasDefaultConfiguration = false;
    for (const QJsonValue value : graph.value(QStringLiteral("configurations")).toArray())
    {
        const QJsonObject configuration = value.toObject();
        if (configuration.value(QStringLiteral("id")).toString() != defaultConfiguration)
        {
            continue;
        }
        hasDefaultConfiguration = true;
        usize accumulationCount = 0;
        usize toneMappingCount = 0;
        for (const QJsonValue node : configuration.value(QStringLiteral("nodes")).toArray())
        {
            const QString kind = node.toObject().value(QStringLiteral("kind")).toString();
            accumulationCount += kind == QStringLiteral("Accumulate") ? 1 : 0;
            toneMappingCount += kind == QStringLiteral("ToneMap") ? 1 : 0;
        }
        CHECK(accumulationCount == 1);
        CHECK(toneMappingCount == 1);
    }
    REQUIRE(hasDefaultConfiguration == true);
    CHECK(document.GetDraft(QStringLiteral("main_shaders/reservoir.luslh")).contains("ComputeReconnectionJacobian") ==
          true);
    CHECK(document.GetDraft(COMPUTE_MANIFEST).contains("RESTIR_GI_SPATIAL_MAX_M") == true);
    RequireValidation(workspace);
}

TEST_CASE("ReSTIR GI configuration imports its passes, shader closure and settings on the root canvas",
          "[editor][render-graph][restir-gi-configuration]")
{
    QTemporaryDir project;
    RendererWorkspace workspace({FindTemplatePython(), {}, QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT)});
    workspace.SetProject(project.path(), 1);
    workspace.SetLivePreview(false);
    CustomizeTemplateBase(workspace);
    RenderGraphDocument& document = workspace.GetDocument();
    REQUIRE(workspace.ApplyConfigurationTemplate(QStringLiteral("Indirect"), QStringLiteral("restir-gi")) == true);
    const QByteArray library = document.GetDraft(QStringLiteral("Indirect.lurender.json"));
    for (const char* program : {"RestirGiInitial", "RestirGiTemporal", "RestirGiSpatial", "RestirGiShade"})
    {
        INFO(program);
        CHECK(library.contains(program) == true);
    }
    // Each kernel's include closure arrives with it.
    for (const QString& source : {QStringLiteral("restir_gi/main_shaders/initial.lusl"),
                                  QStringLiteral("restir_gi/main_shaders/temporal.lusl"),
                                  QStringLiteral("restir_gi/main_shaders/spatial.lusl"),
                                  QStringLiteral("restir_gi/main_shaders/shade.lusl"),
                                  QStringLiteral("restir_gi/main_shaders/reservoir.luslh"),
                                  QStringLiteral("restir_gi/main_shaders/transport.luslh")})
    {
        INFO(source.toStdString());
        CHECK(document.GetDraft(source).isEmpty() == false);
    }
    const QByteArray manifest = document.GetDraft(COMPUTE_MANIFEST);
    for (const char* setting : {"RESTIR_GI_SOURCE_DISTRIBUTION",
                                "IS_RESTIR_GI_TARGET_SCATTERED",
                                "RESTIR_GI_PATH_BOUNCES",
                                "IS_RESTIR_GI_TEMPORAL_ENABLED",
                                "RESTIR_GI_TEMPORAL_MAX_M",
                                "IS_RESTIR_GI_SPATIAL_ENABLED",
                                "RESTIR_GI_SPATIAL_MAX_M",
                                "RESTIR_GI_SPATIAL_NEIGHBORS",
                                "RESTIR_GI_SPATIAL_SPARSE_NEIGHBORS",
                                "IS_RESTIR_GI_UNBIASED"})
    {
        INFO(setting);
        CHECK(manifest.contains(setting) == true);
    }
    // The shared ray technique's budgets rise to the template's: the sample path and the spatial reuse's rays.
    const QJsonObject interface = FindRayTechnique(manifest).value(QStringLiteral("scene_interface")).toObject();
    // Five path queries plus the eight smooth-glass chain events before the visible point.
    CHECK(interface.value(QStringLiteral("surface_queries")).toInt() == 13);
    CHECK(interface.value(QStringLiteral("visibility_queries")).toInt() == 16);
    ReplaceRasterSubgraph(document, QStringLiteral("Indirect"));
    REQUIRE(workspace.Save() == true);
    RequireValidation(workspace);
}

TEST_CASE("Conditional ReSTIR template is created from the editor picker with its four passes and three buffers",
          "[editor][render-graph][conditional-restir-template]")
{
    QTemporaryDir project;
    REQUIRE(project.isValid() == true);
    RendererWorkspace workspace({FindTemplatePython(), {}, QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT)});
    workspace.SetProject(project.path(), 1);
    workspace.SetLivePreview(false);
    workspace.show();
    CreateGraphFromPicker(workspace, QStringLiteral("conditional-restir"));
    RenderGraphDocument& document = workspace.GetDocument();
    const QByteArray library = document.GetDraft(QStringLiteral("library.lurender.json"));
    for (const char* identity :
         {"samples", "temporalReservoirs", "spatialReservoirs", "Initial", "Temporal", "Spatial", "Shade"})
    {
        INFO(identity);
        CHECK(library.contains(identity) == true);
    }
    const QByteArray root = document.GetDraft(ROOT_GRAPH);
    CHECK(root.count("\"Accumulate\"") == 1);
    CHECK(root.count("\"ToneMap\"") == 1);
    CHECK(document.GetDraft(QStringLiteral("main_shaders/weights.luslh")).contains("ComputeConditionalMass") == true);
    CHECK(document.GetDraft(COMPUTE_MANIFEST).contains("CRIS_HISTORY_LIMIT") == true);
    CHECK(document.GetDraft(COMPUTE_MANIFEST).contains("CRIS_SUFFIX_BOUNCES") == true);
    CHECK(document.GetDraft(QStringLiteral("main_shaders/tail.luslh")).contains("GenerateScatteringSuffix") == true);
    RequireValidation(workspace);
}

TEST_CASE("Conditional ReSTIR configuration imports its passes, shader closure and settings on the root canvas",
          "[editor][render-graph][conditional-restir-configuration]")
{
    QTemporaryDir project;
    RendererWorkspace workspace({FindTemplatePython(), {}, QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT)});
    workspace.SetProject(project.path(), 1);
    workspace.SetLivePreview(false);
    CustomizeTemplateBase(workspace);
    RenderGraphDocument& document = workspace.GetDocument();
    REQUIRE(workspace.ApplyConfigurationTemplate(QStringLiteral("Indirect"), QStringLiteral("conditional-restir")) ==
            true);
    const QByteArray library = document.GetDraft(QStringLiteral("Indirect.lurender.json"));
    for (const char* program : {"ConditionalRestirInitial",
                                "ConditionalRestirTemporal",
                                "ConditionalRestirSpatial",
                                "ConditionalRestirShade"})
    {
        INFO(program);
        CHECK(library.contains(program) == true);
    }
    // Each kernel's include closure arrives with it.
    for (const QString& source : {QStringLiteral("conditional_restir/main_shaders/initial.lusl"),
                                  QStringLiteral("conditional_restir/main_shaders/temporal.lusl"),
                                  QStringLiteral("conditional_restir/main_shaders/spatial.lusl"),
                                  QStringLiteral("conditional_restir/main_shaders/shade.lusl"),
                                  QStringLiteral("conditional_restir/main_shaders/reservoir.luslh"),
                                  QStringLiteral("conditional_restir/main_shaders/weights.luslh"),
                                  QStringLiteral("conditional_restir/main_shaders/tail.luslh")})
    {
        INFO(source.toStdString());
        CHECK(document.GetDraft(source).isEmpty() == false);
    }
    const QByteArray manifest = document.GetDraft(COMPUTE_MANIFEST);
    for (const char* setting : {"CRIS_INITIAL_CANDIDATES",
                                "CRIS_PREFIX_BOUNCES",
                                "CRIS_SUFFIX_BOUNCES",
                                "IS_CRIS_TEMPORAL_ENABLED",
                                "IS_CRIS_SPATIAL_ENABLED",
                                "CRIS_HISTORY_LIMIT",
                                "CRIS_SPATIAL_NEIGHBORS"})
    {
        INFO(setting);
        CHECK(manifest.contains(setting) == true);
    }
    // The shared ray technique's budgets rise to the template's: the sample path and the spatial reuse's rays.
    const QJsonObject interface = FindRayTechnique(manifest).value(QStringLiteral("scene_interface")).toObject();
    // Eight path queries plus the eight smooth-glass chain events before the primary.
    CHECK(interface.value(QStringLiteral("surface_queries")).toInt() == 16);
    CHECK(interface.value(QStringLiteral("visibility_queries")).toInt() == 2);
    ReplaceRasterSubgraph(document, QStringLiteral("Indirect"));
    REQUIRE(workspace.Save() == true);
    RequireValidation(workspace);
}

TEST_CASE("Line-sampling template is created from the editor picker with Properties hidden",
          "[editor][render-graph][line-sampling-template]")
{
    QTemporaryDir project;
    REQUIRE(project.isValid() == true);
    QWidget properties;
    RendererWorkspace workspace({FindTemplatePython(), {}, QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT)});
    workspace.SetProject(project.path(), 1);
    workspace.SetLivePreview(false);
    QWidget* inspector = workspace.TakeInspectorPanel(&properties);
    inspector->hide();
    properties.hide();
    workspace.show();
    CreateGraphFromPicker(workspace, QStringLiteral("line-sampling"));
    CHECK(inspector->isVisible() == false);
    RenderGraphDocument& document = workspace.GetDocument();
    const QByteArray library = document.GetDraft(QStringLiteral("library.lurender.json"));
    for (const char* program : {"Primary", "ShadeLineSampling", "ShadeVisibleFraction"})
    {
        INFO(program);
        CHECK(library.contains(program) == true);
    }
    // Every pass selects the software triangle loop, so the package needs no ray hardware.
    CHECK(library.count("\"TriangleLoop\"") == 3);
    CHECK(library.contains("NativeQuery") == false);
    const QByteArray root = document.GetDraft(ROOT_GRAPH);
    CHECK(root.indexOf("\"output\"") < root.indexOf("\"visibleFractionOutput\""));
    CHECK(root.count("\"Accumulate\"") == 2);
    CHECK(root.count("\"Export\"") == 2);
    CHECK(document.GetDraft(QStringLiteral("main_shaders/line_sampling.luslh")).contains("FindVisibleLineIntervals") ==
          true);
    const QJsonObject interface =
        FindRayTechnique(document.GetDraft(COMPUTE_MANIFEST)).value(QStringLiteral("scene_interface")).toObject();
    CHECK(interface.value(QStringLiteral("line_queries")).toInt() == 1);
    RequireValidation(workspace);
}

TEST_CASE("Line-sampling snippet applies from Quick Add on the canvas with Properties hidden",
          "[editor][render-graph][line-sampling-configuration]")
{
    QTemporaryDir project;
    QWidget properties;
    RendererWorkspace workspace({FindTemplatePython(), {}, QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT)});
    workspace.SetProject(project.path(), 1);
    workspace.SetLivePreview(false);
    CustomizeTemplateBase(workspace);
    QWidget* inspector = workspace.TakeInspectorPanel(&properties);
    inspector->hide();
    properties.hide();
    workspace.resize(TEMPLATE_WORKSPACE_WIDTH, TEMPLATE_WORKSPACE_HEIGHT);
    workspace.show();
    RenderGraphDocument& document = workspace.GetDocument();
    const QByteArray beforeRoot = document.GetDraft(ROOT_GRAPH);
    const QByteArray beforeManifest = document.GetDraft(COMPUTE_MANIFEST);
    const QStringList beforeFiles = document.GetFiles();
    RenderGraphQuickAdd* paletteOrNull =
        workspace.findChild<RenderGraphQuickAdd*>(QStringLiteral("renderGraphQuickAdd"));
    REQUIRE(paletteOrNull != nullptr);
    paletteOrNull->SetRecent({});
    paletteOrNull->SetPinned({});
    QString offeredConfiguration;
    QTimer::singleShot(0, &workspace, [&offeredConfiguration]() {
        QDialog* dialogOrNull = qobject_cast<QDialog*>(QApplication::activeModalWidget());
        REQUIRE(dialogOrNull != nullptr);
        QComboBox* choiceOrNull =
            dialogOrNull->findChild<QComboBox*>(QStringLiteral("renderGraphConfigurationTemplate"));
        REQUIRE(choiceOrNull != nullptr);
        CHECK(choiceOrNull->currentData().toString() == QStringLiteral("line-sampling"));
        QLineEdit* nameOrNull = dialogOrNull->findChild<QLineEdit*>(QStringLiteral("renderGraphTemplateConfiguration"));
        REQUIRE(nameOrNull != nullptr);
        offeredConfiguration = nameOrNull->text();
        QDialogButtonBox* buttonsOrNull = dialogOrNull->findChild<QDialogButtonBox*>();
        REQUIRE(buttonsOrNull != nullptr);
        buttonsOrNull->button(QDialogButtonBox::Apply)->click();
        CHECK(dialogOrNull->isVisible() == false);
        dialogOrNull->reject();
    });
    REQUIRE(workspace.ShowQuickAdd(QPointF(0.0, 0.0)) == true);
    QLineEdit* searchOrNull = paletteOrNull->findChild<QLineEdit*>(QStringLiteral("renderGraphQuickAddSearch"));
    REQUIRE(searchOrNull != nullptr);
    searchOrNull->setText(QStringLiteral("line sampling"));
    paletteOrNull->SetKind(RenderGraphQuickAddKind::Snippets);
    REQUIRE(paletteOrNull->GetHighlightedKey() == QStringLiteral("snippet:line-sampling"));
    REQUIRE(paletteOrNull->InsertHighlighted() == true);
    CHECK(inspector->isVisible() == false);
    CHECK(offeredConfiguration == QStringLiteral("LineSampling"));
    const QByteArray library = document.GetDraft(QStringLiteral("LineSampling.lurender.json"));
    for (const char* program :
         {"LineSamplingPrimary", "LineSamplingShadeLineSampling", "LineSamplingShadeVisibleFraction"})
    {
        INFO(program);
        CHECK(library.contains(program) == true);
    }
    CHECK(library.contains("visibleFraction") == true);
    for (const QString& source : {QStringLiteral("line_sampling/main_shaders/primary.lusl"),
                                  QStringLiteral("line_sampling/main_shaders/shade.lusl"),
                                  QStringLiteral("line_sampling/main_shaders/hit_record.luslh"),
                                  QStringLiteral("line_sampling/main_shaders/line_sampling.luslh")})
    {
        INFO(source.toStdString());
        CHECK(document.GetDraft(source).isEmpty() == false);
    }
    const QJsonObject interface =
        FindRayTechnique(document.GetDraft(COMPUTE_MANIFEST)).value(QStringLiteral("scene_interface")).toObject();
    CHECK(interface.value(QStringLiteral("version")).toInt() == 1);
    CHECK(interface.value(QStringLiteral("surface_queries")).toInt() >= 1);
    CHECK(interface.value(QStringLiteral("visibility_queries")).toInt() >= 1);
    CHECK(interface.value(QStringLiteral("line_queries")).toInt() == 1);
    const QByteArray afterRoot = document.GetDraft(ROOT_GRAPH);
    const QByteArray afterManifest = document.GetDraft(COMPUTE_MANIFEST);
    workspace.Undo();
    CHECK(document.GetDraft(ROOT_GRAPH) == beforeRoot);
    CHECK(document.GetDraft(COMPUTE_MANIFEST) == beforeManifest);
    CHECK(document.GetFiles() == beforeFiles);
    workspace.Redo();
    CHECK(document.GetDraft(ROOT_GRAPH) == afterRoot);
    CHECK(document.GetDraft(COMPUTE_MANIFEST) == afterManifest);

    ReplaceRasterSubgraph(document, QStringLiteral("LineSampling"));
    REQUIRE(workspace.Save() == true);
    RequireValidation(workspace);
}

TEST_CASE("Line-sampling import raises only the line budget it declares",
          "[editor][render-graph][line-sampling-configuration]")
{
    QTemporaryDir project;
    RendererWorkspace workspace({});
    workspace.SetProject(project.path(), 1);
    tests::SetTemplateAuthoringProfiles(workspace.GetDocument());
    workspace.SetLivePreview(false);
    RenderGraphDocument& document = workspace.GetDocument();
    QString error;
    // Other scene compute templates declare no line budget and leave the field absent.
    REQUIRE(document.ApplyConfigurationTemplate(ROOT_GRAPH, QStringLiteral("Compute"), COMPUTE_TEMPLATE, error) ==
            RenderGraphDocumentStatus::Ok);
    QJsonObject interface =
        FindRayTechnique(document.GetDraft(COMPUTE_MANIFEST)).value(QStringLiteral("scene_interface")).toObject();
    CHECK(interface.contains(QStringLiteral("line_queries")) == false);
    REQUIRE(document.ApplyConfigurationTemplate(ROOT_GRAPH,
                                                QStringLiteral("Lines"),
                                                QStringLiteral("line-sampling"),
                                                error) == RenderGraphDocumentStatus::Ok);
    interface =
        FindRayTechnique(document.GetDraft(COMPUTE_MANIFEST)).value(QStringLiteral("scene_interface")).toObject();
    CHECK(interface.value(QStringLiteral("line_queries")).toInt() == 1);
    // A larger authored line budget is retained by a later import.
    constexpr int32 AUTHORED_LINE_QUERIES = 4;
    QJsonObject manifest = QJsonDocument::fromJson(document.GetDraft(COMPUTE_MANIFEST)).object();
    QJsonArray techniques = manifest.value(QStringLiteral("techniques")).toArray();
    for (qsizetype index = 0; index < techniques.size(); ++index)
    {
        QJsonObject technique = techniques.at(index).toObject();
        if (technique.value(QStringLiteral("id")) != QStringLiteral("RendererTriangles.RayTracing"))
        {
            continue;
        }
        interface.insert(QStringLiteral("line_queries"), AUTHORED_LINE_QUERIES);
        technique.insert(QStringLiteral("scene_interface"), interface);
        techniques.replace(index, technique);
    }
    manifest.insert(QStringLiteral("techniques"), techniques);
    REQUIRE(document.SetText(COMPUTE_MANIFEST, EncodeCanonicalJson(manifest)) == RenderGraphDocumentStatus::Ok);
    REQUIRE(document.ApplyConfigurationTemplate(ROOT_GRAPH,
                                                QStringLiteral("MoreLines"),
                                                QStringLiteral("line-sampling"),
                                                error) == RenderGraphDocumentStatus::Ok);
    CHECK(FindRayTechnique(document.GetDraft(COMPUTE_MANIFEST))
              .value(QStringLiteral("scene_interface"))
              .toObject()
              .value(QStringLiteral("line_queries"))
              .toInt() == AUTHORED_LINE_QUERIES);
}

TEST_CASE("RIS projected-solid-angle template is created from the editor picker with three compared outputs",
          "[editor][render-graph][ris-projected-solid-angle-template]")
{
    QTemporaryDir project;
    REQUIRE(project.isValid() == true);
    RendererWorkspace workspace({FindTemplatePython(), {}, QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT)});
    workspace.SetProject(project.path(), 1);
    workspace.SetLivePreview(false);
    workspace.show();
    CreateGraphFromPicker(workspace, QStringLiteral("ris-projected-solid-angle"));
    RenderGraphDocument& document = workspace.GetDocument();
    const QByteArray library = document.GetDraft(QStringLiteral("library.lurender.json"));
    for (const char* program : {"Primary", "ShadeMultipleImportance", "ShadeLightSampling", "ShadeBsdfSampling"})
    {
        INFO(program);
        CHECK(library.contains(program) == true);
    }
    // Every pass walks the compute BVH, so the package needs no ray hardware.
    CHECK(library.count("\"ComputeBvh\"") == 4);
    CHECK(library.contains("NativeQuery") == false);
    const QByteArray root = document.GetDraft(ROOT_GRAPH);
    // The combined estimator is exported first, so the viewport shows it by default.
    CHECK(root.indexOf("\"output\"") < root.indexOf("\"lightSamplingOutput\""));
    CHECK(root.count("\"Accumulate\"") == 3);
    CHECK(root.count("\"Export\"") == 3);
    CHECK(document.GetDraft(QStringLiteral("main_shaders/projected_solid_angle_light.luslh"))
              .contains("ComputeClampedOptimalMisWeights") == true);
    const QByteArray manifest = document.GetDraft(COMPUTE_MANIFEST);
    for (const char* setting : {"RIS_CANDIDATE_COUNT",
                                "RIS_NORMALIZATION_CANDIDATE_COUNT",
                                "RIS_TARGET",
                                "PROJECTED_SOLID_ANGLE_MIS_VISIBILITY"})
    {
        INFO(setting);
        CHECK(manifest.contains(setting) == true);
    }
    const QJsonObject interface = FindRayTechnique(manifest).value(QStringLiteral("scene_interface")).toObject();
    CHECK(interface.value(QStringLiteral("visibility_queries")).toInt() == 2);
    CHECK(interface.value(QStringLiteral("polygonal_light_sampling")).toBool() == true);
    RequireValidation(workspace);
}

TEST_CASE("RIS projected-solid-angle import enables the polygonal-light helpers on the shared ray technique",
          "[editor][render-graph][ris-projected-solid-angle-configuration]")
{
    QTemporaryDir project;
    RendererWorkspace workspace({});
    workspace.SetProject(project.path(), 1);
    tests::SetTemplateAuthoringProfiles(workspace.GetDocument());
    workspace.SetLivePreview(false);
    RenderGraphDocument& document = workspace.GetDocument();
    QString error;
    // Other scene compute templates leave the helper requirement absent.
    REQUIRE(document.ApplyConfigurationTemplate(ROOT_GRAPH, QStringLiteral("Compute"), COMPUTE_TEMPLATE, error) ==
            RenderGraphDocumentStatus::Ok);
    QJsonObject interface =
        FindRayTechnique(document.GetDraft(COMPUTE_MANIFEST)).value(QStringLiteral("scene_interface")).toObject();
    CHECK(interface.contains(QStringLiteral("polygonal_light_sampling")) == false);
    REQUIRE(document.ApplyConfigurationTemplate(ROOT_GRAPH,
                                                QStringLiteral("Ris"),
                                                QStringLiteral("ris-projected-solid-angle"),
                                                error) == RenderGraphDocumentStatus::Ok);
    const QByteArray library = document.GetDraft(QStringLiteral("Ris.lurender.json"));
    for (const char* program : {"RisProjectedSolidAnglePrimary",
                                "RisProjectedSolidAngleShadeMultipleImportance",
                                "RisProjectedSolidAngleShadeLightSampling",
                                "RisProjectedSolidAngleShadeBsdfSampling"})
    {
        INFO(program);
        CHECK(library.contains(program) == true);
    }
    for (const QString& source :
         {QStringLiteral("ris_projected_solid_angle/main_shaders/primary.lusl"),
          QStringLiteral("ris_projected_solid_angle/main_shaders/shade.lusl"),
          QStringLiteral("ris_projected_solid_angle/main_shaders/hit_record.luslh"),
          QStringLiteral("ris_projected_solid_angle/main_shaders/resampled_light.luslh"),
          QStringLiteral("ris_projected_solid_angle/main_shaders/projected_solid_angle_light.luslh")})
    {
        INFO(source.toStdString());
        CHECK(document.GetDraft(source).isEmpty() == false);
    }
    interface =
        FindRayTechnique(document.GetDraft(COMPUTE_MANIFEST)).value(QStringLiteral("scene_interface")).toObject();
    CHECK(interface.value(QStringLiteral("visibility_queries")).toInt() >= 2);
    CHECK(interface.value(QStringLiteral("polygonal_light_sampling")).toBool() == true);
    // A later import of a template without the requirement keeps it.
    REQUIRE(document.ApplyConfigurationTemplate(ROOT_GRAPH,
                                                QStringLiteral("MoreCompute"),
                                                QStringLiteral("simple-compute-ray-tracing"),
                                                error) == RenderGraphDocumentStatus::Ok);
    CHECK(FindRayTechnique(document.GetDraft(COMPUTE_MANIFEST))
              .value(QStringLiteral("scene_interface"))
              .toObject()
              .value(QStringLiteral("polygonal_light_sampling"))
              .toBool() == true);
}

TEST_CASE("Polygonal-light-sampling template is created from the editor picker with four compared outputs",
          "[editor][render-graph][polygonal-light-sampling-template]")
{
    QTemporaryDir project;
    REQUIRE(project.isValid() == true);
    RendererWorkspace workspace({FindTemplatePython(), {}, QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT)});
    workspace.SetProject(project.path(), 1);
    workspace.SetLivePreview(false);
    workspace.show();
    CreateGraphFromPicker(workspace, QStringLiteral("polygonal-light-sampling"));
    RenderGraphDocument& document = workspace.GetDocument();
    const QByteArray library = document.GetDraft(QStringLiteral("library.lurender.json"));
    for (const char* program :
         {"ShadeClampedOptimalMis", "ShadeBalanceHeuristic", "ShadeProjectedSolidAngle", "ShadeLtc"})
    {
        INFO(program);
        CHECK(library.contains(program) == true);
    }
    // Every pass walks the compute BVH, so the package needs no ray hardware.
    CHECK(library.count("\"ComputeBvh\"") == 4);
    CHECK(library.contains("NativeQuery") == false);
    const QByteArray root = document.GetDraft(ROOT_GRAPH);
    // Clamped optimal MIS is exported first, so the viewport shows it by default.
    CHECK(root.indexOf("\"output\"") < root.indexOf("\"balanceHeuristicOutput\""));
    CHECK(root.count("\"Accumulate\"") == 4);
    CHECK(root.count("\"Export\"") == 4);
    CHECK(document.GetDraft(QStringLiteral("main_shaders/polygonal_light.luslh"))
              .contains("ComputePolygonalLightWeight") == true);
    const QByteArray manifest = document.GetDraft(COMPUTE_MANIFEST);
    CHECK(manifest.contains("PROJECTED_SOLID_ANGLE_MIS_VISIBILITY") == true);
    const QJsonObject interface = FindRayTechnique(manifest).value(QStringLiteral("scene_interface")).toObject();
    CHECK(interface.value(QStringLiteral("visibility_queries")).toInt() == 16);
    CHECK(interface.value(QStringLiteral("polygonal_light_sampling")).toBool() == true);
    RequireValidation(workspace);
}

TEST_CASE("Polygonal-light-sampling import prefixes its programs and raises the shared visibility budget",
          "[editor][render-graph][polygonal-light-sampling-configuration]")
{
    QTemporaryDir project;
    RendererWorkspace workspace({});
    workspace.SetProject(project.path(), 1);
    tests::SetTemplateAuthoringProfiles(workspace.GetDocument());
    workspace.SetLivePreview(false);
    RenderGraphDocument& document = workspace.GetDocument();
    QString error;
    REQUIRE(document.ApplyConfigurationTemplate(ROOT_GRAPH,
                                                QStringLiteral("Polygonal"),
                                                QStringLiteral("polygonal-light-sampling"),
                                                error) == RenderGraphDocumentStatus::Ok);
    const QByteArray library = document.GetDraft(QStringLiteral("Polygonal.lurender.json"));
    for (const char* program : {"PolygonalLightShadeClampedOptimalMis",
                                "PolygonalLightShadeBalanceHeuristic",
                                "PolygonalLightShadeProjectedSolidAngle",
                                "PolygonalLightShadeLtc"})
    {
        INFO(program);
        CHECK(library.contains(program) == true);
    }
    for (const QString& source : {QStringLiteral("polygonal_light_sampling/main_shaders/shade.lusl"),
                                  QStringLiteral("polygonal_light_sampling/main_shaders/hit_record.luslh"),
                                  QStringLiteral("polygonal_light_sampling/main_shaders/polygonal_light.luslh")})
    {
        INFO(source.toStdString());
        CHECK(document.GetDraft(source).isEmpty() == false);
    }
    const QJsonObject interface =
        FindRayTechnique(document.GetDraft(COMPUTE_MANIFEST)).value(QStringLiteral("scene_interface")).toObject();
    CHECK(interface.value(QStringLiteral("visibility_queries")).toInt() == 16);
    CHECK(interface.value(QStringLiteral("polygonal_light_sampling")).toBool() == true);
}

TEST_CASE("Rough pair slicing is available as a graph and an importable cached configuration",
          "[editor][render-graph][rough-pair-slice-template]")
{
    QTemporaryDir project;
    QWidget properties;
    REQUIRE(project.isValid() == true);
    RendererWorkspace workspace({FindTemplatePython(), {}, QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT)});
    workspace.SetProject(project.path(), 1);
    workspace.SetLivePreview(false);
    QWidget* inspector = workspace.TakeInspectorPanel(&properties);
    inspector->hide();
    properties.hide();
    workspace.resize(TEMPLATE_WORKSPACE_WIDTH, TEMPLATE_WORKSPACE_HEIGHT);
    workspace.show();
    const QString identity = QStringLiteral("rough-pair-slice");
    CreateGraphFromPicker(workspace, identity);
    RenderGraphDocument& document = workspace.GetDocument();
    const QByteArray root = document.GetDraft(ROOT_GRAPH);
    CHECK(root.contains("CachedNeighbors") == true);
    CHECK(root.contains("FreshSlice") == true);
    CHECK(document.GetDraft(QStringLiteral("main_shaders/rough_pair_transport.luslh")).isEmpty() == false);
    RequireValidation(workspace);
    RenderGraphQuickAdd* paletteOrNull =
        workspace.findChild<RenderGraphQuickAdd*>(QStringLiteral("renderGraphQuickAdd"));
    REQUIRE(paletteOrNull != nullptr);
    paletteOrNull->SetRecent({});
    paletteOrNull->SetPinned({});
    QTimer::singleShot(0, &workspace, [&identity]() {
        QDialog* dialogOrNull = qobject_cast<QDialog*>(QApplication::activeModalWidget());
        REQUIRE(dialogOrNull != nullptr);
        QComboBox* choiceOrNull =
            dialogOrNull->findChild<QComboBox*>(QStringLiteral("renderGraphConfigurationTemplate"));
        REQUIRE(choiceOrNull != nullptr);
        CHECK(choiceOrNull->currentData().toString() == identity);
        QDialogButtonBox* buttonsOrNull = dialogOrNull->findChild<QDialogButtonBox*>();
        REQUIRE(buttonsOrNull != nullptr);
        buttonsOrNull->button(QDialogButtonBox::Apply)->click();
        CHECK(dialogOrNull->isVisible() == false);
        dialogOrNull->reject();
    });
    REQUIRE(workspace.ShowQuickAdd(QPointF{}) == true);
    QLineEdit* searchOrNull = paletteOrNull->findChild<QLineEdit*>(QStringLiteral("renderGraphQuickAddSearch"));
    REQUIRE(searchOrNull != nullptr);
    searchOrNull->setText(QStringLiteral("rough pair slice sampling"));
    paletteOrNull->SetKind(RenderGraphQuickAddKind::Snippets);
    REQUIRE(paletteOrNull->GetHighlightedKey() == QStringLiteral("snippet:rough-pair-slice"));
    REQUIRE(paletteOrNull->InsertHighlighted() == true);
    CHECK(inspector->isVisible() == false);
    const QString libraryPath = QStringLiteral("CachedNeighbors.lurender.json");
    const QByteArray library = document.GetDraft(libraryPath);
    CHECK(library.contains("RoughPairSliceStoreRoughPairSources") == true);
    CHECK(library.contains("RoughPairSliceShadeRoughPairCached") == true);
    CHECK(document.GetDraft(QStringLiteral("rough_pair_slice/main_shaders/rough_pair_transport.luslh")).isEmpty() ==
          false);
    workspace.Undo();
    CHECK(document.GetDraft(ROOT_GRAPH) == root);
    CHECK(document.GetDraft(libraryPath).isEmpty() == true);
    workspace.Redo();
    CHECK(document.GetDraft(libraryPath) == library);
    RequireValidation(workspace);
}

TEST_CASE("Slice-sampling-luminaire template is created from the editor picker with three compared outputs",
          "[editor][render-graph][slice-sampling-luminaire-template]")
{
    QTemporaryDir project;
    REQUIRE(project.isValid() == true);
    RendererWorkspace workspace({FindTemplatePython(), {}, QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT)});
    workspace.SetProject(project.path(), 1);
    workspace.SetLivePreview(false);
    workspace.show();
    CreateGraphFromPicker(workspace, QStringLiteral("slice-sampling-luminaire"));
    RenderGraphDocument& document = workspace.GetDocument();
    const QByteArray library = document.GetDraft(QStringLiteral("library.lurender.json"));
    for (const char* program : {"ShadeDefensiveSliceSampling", "ShadeSliceSampling", "ShadeUniformArea"})
    {
        INFO(program);
        CHECK(library.contains(program) == true);
    }
    // Every pass walks the compute BVH, so the package needs no ray hardware.
    CHECK(library.count("\"ComputeBvh\"") == 3);
    CHECK(library.contains("NativeQuery") == false);
    const QByteArray root = document.GetDraft(ROOT_GRAPH);
    // The defensive mixture is exported first, so the viewport shows it by default.
    CHECK(root.indexOf("\"output\"") < root.indexOf("\"sliceSamplingOutput\""));
    CHECK(root.count("\"Accumulate\"") == 3);
    CHECK(root.count("\"Export\"") == 3);
    // The luminaire's tile tables and seed equation arrive as project-owned sources the author can edit; the panel's
    // placement and beam profile are World data, read from the scene.
    CHECK(document.GetDraft(QStringLiteral("main_shaders/luminaire.luslh")).contains("LUMINAIRE_TILE_STEERING") ==
          true);
    CHECK(document.GetDraft(QStringLiteral("main_shaders/luminaire.luslh")).contains("LUMINAIRE_CENTER_WORLD") ==
          false);
    CHECK(document.GetDraft(QStringLiteral("main_shaders/shade.lusl")).contains("GetLuminaireInfo") == true);
    CHECK(document.GetDraft(QStringLiteral("main_shaders/slice_sampling.luslh")).contains("TrySolveSeedEquation") ==
          true);
    const QByteArray manifest = document.GetDraft(COMPUTE_MANIFEST);
    CHECK(manifest.contains("SLICE_DEFENSIVE_FRACTION") == true);
    CHECK(manifest.contains("LUMINAIRE_BEAM_WIDTH") == false);
    const QJsonObject interface = FindRayTechnique(manifest).value(QStringLiteral("scene_interface")).toObject();
    CHECK(interface.value(QStringLiteral("visibility_queries")).toInt() >= 1);
    CHECK(interface.contains(QStringLiteral("polygonal_light_sampling")) == false);
    // The created graph routes the luminaire to its output, so the viewport checks the World's luminaires.
    CHECK(IsRenderGraphLuminaireRoute(
              document,
              QJsonDocument::fromJson(root).object().value(QStringLiteral("default")).toString()) == true);
    RequireValidation(workspace);
}

TEST_CASE("Slice-sampling-luminaire import prefixes its programs and copies its luminaire sources",
          "[editor][render-graph][slice-sampling-luminaire-configuration]")
{
    QTemporaryDir project;
    RendererWorkspace workspace({});
    workspace.SetProject(project.path(), 1);
    tests::SetTemplateAuthoringProfiles(workspace.GetDocument());
    workspace.SetLivePreview(false);
    RenderGraphDocument& document = workspace.GetDocument();
    QString error;
    REQUIRE(document.ApplyConfigurationTemplate(ROOT_GRAPH,
                                                QStringLiteral("Luminaire"),
                                                QStringLiteral("slice-sampling-luminaire"),
                                                error) == RenderGraphDocumentStatus::Ok);
    const QByteArray library = document.GetDraft(QStringLiteral("Luminaire.lurender.json"));
    for (const char* program : {"SliceSamplingShadeDefensiveSliceSampling",
                                "SliceSamplingShadeSliceSampling",
                                "SliceSamplingShadeUniformArea"})
    {
        INFO(program);
        CHECK(library.contains(program) == true);
    }
    for (const QString& source : {QStringLiteral("slice_sampling_luminaire/main_shaders/shade.lusl"),
                                  QStringLiteral("slice_sampling_luminaire/main_shaders/hit_record.luslh"),
                                  QStringLiteral("slice_sampling_luminaire/main_shaders/slice_sampling.luslh"),
                                  QStringLiteral("slice_sampling_luminaire/main_shaders/luminaire.luslh")})
    {
        INFO(source.toStdString());
        CHECK(document.GetDraft(source).isEmpty() == false);
    }
    const QByteArray manifest = document.GetDraft(COMPUTE_MANIFEST);
    CHECK(manifest.contains("SLICE_DEFENSIVE_FRACTION") == true);
    const QJsonObject interface = FindRayTechnique(manifest).value(QStringLiteral("scene_interface")).toObject();
    CHECK(interface.value(QStringLiteral("visibility_queries")).toInt() >= 1);
}

namespace
{
/// The point-and-line MIS template's registry identity.
QString GetPointLineTemplate()
{
    return QStringLiteral("salesin-jarosz-lines");
}

/// A Graph setting's current value in a manifest draft.
float64 GetGraphSetting(const QByteArray& manifest, const QString& identity)
{
    for (const QJsonValueConstRef value :
         QJsonDocument::fromJson(manifest).object().value(QStringLiteral("settings")).toArray())
    {
        if (value.toObject().value(QStringLiteral("id")).toString() == identity)
        {
            return value.toObject().value(QStringLiteral("value")).toDouble();
        }
    }
    FAIL("missing Graph setting " << identity.toStdString());
    return 0;
}

/// The imported template's PointLine-prefixed passes, settings and declared query budgets.
void CheckPointLineImport(const RenderGraphDocument& document, const QString& library)
{
    const QByteArray graph = document.GetDraft(library);
    for (const char* program : {"PointLinePrimary",
                                "PointLineShadeMultipleImportance",
                                "PointLineShadeLineSampling",
                                "PointLineShadePointSampling"})
    {
        INFO(program);
        CHECK(graph.contains(program) == true);
    }
    CHECK(graph.count("\"TriangleLoop\"") == 4);
    CHECK(graph.contains("NativeQuery") == false);
    CHECK(graph.contains("lineSampling") == true);
    CHECK(graph.contains("pointSampling") == true);
    for (const QString& source : {QStringLiteral("salesin_jarosz_lines/main_shaders/primary.lusl"),
                                  QStringLiteral("salesin_jarosz_lines/main_shaders/shade.lusl"),
                                  QStringLiteral("salesin_jarosz_lines/main_shaders/hit_record.luslh"),
                                  QStringLiteral("salesin_jarosz_lines/main_shaders/line_sampling.luslh"),
                                  QStringLiteral("salesin_jarosz_lines/main_shaders/multiple_importance.luslh")})
    {
        INFO(source.toStdString());
        CHECK(document.GetDraft(source).isEmpty() == false);
    }
    const QByteArray manifest = document.GetDraft(COMPUTE_MANIFEST);
    CHECK(GetGraphSetting(manifest, QStringLiteral("POINT_LINE_MIS_HEURISTIC")) == 0);
    CHECK(GetGraphSetting(manifest, QStringLiteral("POINT_LINE_MIS_POWER_EXPONENT")) == 2);
    const QJsonObject interface = FindRayTechnique(manifest).value(QStringLiteral("scene_interface")).toObject();
    CHECK(interface.value(QStringLiteral("version")).toInt() == 1);
    CHECK(interface.value(QStringLiteral("surface_queries")).toInt() >= 1);
    CHECK(interface.value(QStringLiteral("visibility_queries")).toInt() >= 2);
    CHECK(interface.value(QStringLiteral("line_queries")).toInt() == 6);
}
} // namespace

TEST_CASE("Salesin and Jarosz template settings edit and save from the canvas with Properties hidden",
          "[editor][render-graph][point-line-template]")
{
    QTemporaryDir project;
    REQUIRE(project.isValid() == true);
    QWidget properties;
    RendererWorkspace workspace({FindTemplatePython(), {}, QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT)});
    workspace.SetProject(project.path(), 1);
    workspace.SetLivePreview(false);
    workspace.resize(TEMPLATE_WORKSPACE_WIDTH, TEMPLATE_WORKSPACE_HEIGHT);
    QWidget* inspector = workspace.TakeInspectorPanel(&properties);
    inspector->hide();
    properties.hide();
    workspace.show();
    CreateGraphFromPicker(workspace, GetPointLineTemplate());
    CHECK(inspector->isVisible() == false);
    RenderGraphDocument& document = workspace.GetDocument();
    const QByteArray library = document.GetDraft(QStringLiteral("library.lurender.json"));
    for (const char* program : {"Primary", "ShadeMultipleImportance", "ShadeLineSampling", "ShadePointSampling"})
    {
        INFO(program);
        CHECK(library.contains(program) == true);
    }
    // Every pass selects the software triangle loop, so the package needs no ray hardware.
    CHECK(library.count("\"TriangleLoop\"") == 4);
    CHECK(library.contains("NativeQuery") == false);
    const QByteArray root = document.GetDraft(ROOT_GRAPH);
    // The combined image is exported first, so the viewport shows it by default.
    CHECK(root.indexOf("\"output\"") < root.indexOf("\"lineSamplingOutput\""));
    CHECK(root.indexOf("\"lineSamplingOutput\"") < root.indexOf("\"pointSamplingOutput\""));
    CHECK(root.count("\"Accumulate\"") == 3);
    CHECK(root.count("\"Export\"") == 3);
    CHECK(document.GetDraft(QStringLiteral("main_shaders/multiple_importance.luslh")).contains("ComputeMisWeight") ==
          true);
    CHECK(document.GetDraft(QStringLiteral("main_shaders/line_sampling.luslh")).contains("EvaluateLineDensity") ==
          true);
    const QJsonObject interface =
        FindRayTechnique(document.GetDraft(COMPUTE_MANIFEST)).value(QStringLiteral("scene_interface")).toObject();
    CHECK(interface.value(QStringLiteral("visibility_queries")).toInt() == 2);
    CHECK(interface.value(QStringLiteral("line_queries")).toInt() == 6);
    const QByteArray original = document.GetDraft(COMPUTE_MANIFEST);
    REQUIRE(GetGraphSetting(original, QStringLiteral("POINT_LINE_MIS_HEURISTIC")) == 0);

    // Background menu -> Edit Graph Settings...: choose the power heuristic and commit with Return.
    bool hasOpenedSettings = false;
    QTimer::singleShot(0, &workspace, [&workspace, &hasOpenedSettings]() {
        QMenu* menuOrNull = qobject_cast<QMenu*>(QApplication::activePopupWidget());
        REQUIRE(menuOrNull != nullptr);
        QAction* settingsOrNull = menuOrNull->findChild<QAction*>(QStringLiteral("renderGraphEditSettingsAction"));
        REQUIRE(settingsOrNull != nullptr);
        REQUIRE(settingsOrNull->isEnabled() == true);
        menuOrNull->close();
        QTimer::singleShot(0, &workspace, [&hasOpenedSettings]() {
            QDialog* dialogOrNull = qobject_cast<QDialog*>(QApplication::activeModalWidget());
            REQUIRE(dialogOrNull != nullptr);
            QSpinBox* heuristicOrNull =
                dialogOrNull->findChild<QSpinBox*>(QStringLiteral("renderGraphSetting_POINT_LINE_MIS_HEURISTIC"));
            REQUIRE(heuristicOrNull != nullptr);
            // Only balance (0) and power (1) are offered.
            CHECK(heuristicOrNull->maximum() == 1);
            heuristicOrNull->setFocus();
            heuristicOrNull->selectAll();
            QTest::keyClicks(heuristicOrNull, QStringLiteral("1"));
            QSignalSpy committed(heuristicOrNull, &QSpinBox::editingFinished);
            QTest::keyClick(heuristicOrNull, Qt::Key_Return);
            CHECK(committed.count() > 0);
            hasOpenedSettings = true;
            dialogOrNull->reject();
        });
        settingsOrNull->trigger();
    });
    RenderGraphCanvas& canvas = workspace.GetCanvas();
    const QPoint position = PrepareBlankCanvasPoint(canvas);
    QContextMenuEvent context(QContextMenuEvent::Mouse, position, canvas.viewport()->mapToGlobal(position));
    QCoreApplication::sendEvent(canvas.viewport(), &context);
    REQUIRE(hasOpenedSettings == true);
    CHECK(inspector->isVisible() == false);
    CHECK(GetGraphSetting(document.GetDraft(COMPUTE_MANIFEST), QStringLiteral("POINT_LINE_MIS_HEURISTIC")) == 1);
    CHECK(document.GetSaved(COMPUTE_MANIFEST) == original);
    REQUIRE(workspace.CanUndo() == true);
    workspace.Undo();
    CHECK(GetGraphSetting(document.GetDraft(COMPUTE_MANIFEST), QStringLiteral("POINT_LINE_MIS_HEURISTIC")) == 0);
    workspace.Redo();
    CHECK(GetGraphSetting(document.GetDraft(COMPUTE_MANIFEST), QStringLiteral("POINT_LINE_MIS_HEURISTIC")) == 1);
    REQUIRE(workspace.Save() == true);
    RequireValidation(workspace);
    RenderGraphDocument reloaded;
    const QString path = QDir(project.path()).filePath(QStringLiteral("graphs/Main/main.lurender.json"));
    REQUIRE(reloaded.Load(QFileInfo(path).absolutePath(), ROOT_GRAPH) == RenderGraphDocumentStatus::Ok);
    CHECK(GetGraphSetting(reloaded.GetDraft(COMPUTE_MANIFEST), QStringLiteral("POINT_LINE_MIS_HEURISTIC")) == 1);
}

TEST_CASE("Salesin and Jarosz template settings edit and save through Properties",
          "[editor][render-graph][point-line-template]")
{
    QTemporaryDir project;
    REQUIRE(project.isValid() == true);
    QWidget properties;
    RendererWorkspace workspace({FindTemplatePython(), {}, QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT)});
    workspace.SetProject(project.path(), 1);
    workspace.SetLivePreview(false);
    QScrollArea* inspector = qobject_cast<QScrollArea*>(workspace.TakeInspectorPanel(&properties));
    REQUIRE(inspector != nullptr);
    QVBoxLayout* layout = new QVBoxLayout(&properties);
    layout->addWidget(inspector);
    inspector->show();
    workspace.show();
    CreateGraphFromPicker(workspace, GetPointLineTemplate());
    properties.resize(TEMPLATE_PROPERTIES_WIDTH, TEMPLATE_PROPERTIES_HEIGHT);
    properties.show();
    REQUIRE(workspace.SelectNode(ROOT_GRAPH, QStringLiteral("Default"), QStringLiteral("output")) == true);
    QApplication::processEvents();
    QToolButton* sectionOrNull = inspector->findChild<QToolButton*>(QStringLiteral("renderGraphToggleSettings"));
    REQUIRE(sectionOrNull != nullptr);
    if (sectionOrNull->isChecked() == false)
    {
        sectionOrNull->click();
    }
    QApplication::processEvents();
    QSpinBox* heuristicOrNull =
        inspector->findChild<QSpinBox*>(QStringLiteral("renderGraphSetting_POINT_LINE_MIS_HEURISTIC"));
    QDoubleSpinBox* exponentOrNull =
        inspector->findChild<QDoubleSpinBox*>(QStringLiteral("renderGraphSetting_POINT_LINE_MIS_POWER_EXPONENT"));
    REQUIRE(heuristicOrNull != nullptr);
    REQUIRE(exponentOrNull != nullptr);
    CHECK(heuristicOrNull->isVisible() == true);
    RenderGraphDocument& document = workspace.GetDocument();
    const QByteArray original = document.GetDraft(COMPUTE_MANIFEST);
    heuristicOrNull->setValue(1);
    Q_EMIT heuristicOrNull->editingFinished();
    constexpr float64 POWER_EXPONENT = 3;
    exponentOrNull->setValue(POWER_EXPONENT);
    Q_EMIT exponentOrNull->editingFinished();
    CHECK(GetGraphSetting(document.GetDraft(COMPUTE_MANIFEST), QStringLiteral("POINT_LINE_MIS_HEURISTIC")) == 1);
    CHECK(GetGraphSetting(document.GetDraft(COMPUTE_MANIFEST), QStringLiteral("POINT_LINE_MIS_POWER_EXPONENT")) ==
          POWER_EXPONENT);
    CHECK(document.GetSaved(COMPUTE_MANIFEST) == original);
    REQUIRE(workspace.CanUndo() == true);
    workspace.Undo();
    CHECK(GetGraphSetting(document.GetDraft(COMPUTE_MANIFEST), QStringLiteral("POINT_LINE_MIS_POWER_EXPONENT")) == 2);
    workspace.Redo();
    REQUIRE(workspace.Save() == true);
    CHECK(GetGraphSetting(document.GetSaved(COMPUTE_MANIFEST), QStringLiteral("POINT_LINE_MIS_HEURISTIC")) == 1);
    CHECK(GetGraphSetting(document.GetSaved(COMPUTE_MANIFEST), QStringLiteral("POINT_LINE_MIS_POWER_EXPONENT")) ==
          POWER_EXPONENT);
    RequireValidation(workspace);
}

TEST_CASE("Salesin and Jarosz snippet applies from Quick Add on the canvas with Properties hidden",
          "[editor][render-graph][point-line-configuration]")
{
    QTemporaryDir project;
    QWidget properties;
    RendererWorkspace workspace({FindTemplatePython(), {}, QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT)});
    workspace.SetProject(project.path(), 1);
    workspace.SetLivePreview(false);
    CustomizeTemplateBase(workspace);
    QWidget* inspector = workspace.TakeInspectorPanel(&properties);
    inspector->hide();
    properties.hide();
    workspace.resize(TEMPLATE_WORKSPACE_WIDTH, TEMPLATE_WORKSPACE_HEIGHT);
    workspace.show();
    RenderGraphDocument& document = workspace.GetDocument();
    const QByteArray beforeRoot = document.GetDraft(ROOT_GRAPH);
    const QByteArray beforeManifest = document.GetDraft(COMPUTE_MANIFEST);
    const QStringList beforeFiles = document.GetFiles();
    RenderGraphQuickAdd* paletteOrNull =
        workspace.findChild<RenderGraphQuickAdd*>(QStringLiteral("renderGraphQuickAdd"));
    REQUIRE(paletteOrNull != nullptr);
    paletteOrNull->SetRecent({});
    paletteOrNull->SetPinned({});
    QString offeredConfiguration;
    QTimer::singleShot(0, &workspace, [&offeredConfiguration]() {
        QDialog* dialogOrNull = qobject_cast<QDialog*>(QApplication::activeModalWidget());
        REQUIRE(dialogOrNull != nullptr);
        QComboBox* choiceOrNull =
            dialogOrNull->findChild<QComboBox*>(QStringLiteral("renderGraphConfigurationTemplate"));
        REQUIRE(choiceOrNull != nullptr);
        CHECK(choiceOrNull->currentData().toString() == GetPointLineTemplate());
        QLineEdit* nameOrNull = dialogOrNull->findChild<QLineEdit*>(QStringLiteral("renderGraphTemplateConfiguration"));
        REQUIRE(nameOrNull != nullptr);
        offeredConfiguration = nameOrNull->text();
        QDialogButtonBox* buttonsOrNull = dialogOrNull->findChild<QDialogButtonBox*>();
        REQUIRE(buttonsOrNull != nullptr);
        buttonsOrNull->button(QDialogButtonBox::Apply)->click();
        CHECK(dialogOrNull->isVisible() == false);
        dialogOrNull->reject();
    });
    REQUIRE(workspace.ShowQuickAdd(QPointF(0.0, 0.0)) == true);
    QLineEdit* searchOrNull = paletteOrNull->findChild<QLineEdit*>(QStringLiteral("renderGraphQuickAddSearch"));
    REQUIRE(searchOrNull != nullptr);
    searchOrNull->setText(QStringLiteral("salesin"));
    paletteOrNull->SetKind(RenderGraphQuickAddKind::Snippets);
    REQUIRE(paletteOrNull->GetHighlightedKey() == QStringLiteral("snippet:salesin-jarosz-lines"));
    REQUIRE(paletteOrNull->InsertHighlighted() == true);
    CHECK(inspector->isVisible() == false);
    CHECK(offeredConfiguration == QStringLiteral("PointLineMis"));
    CheckPointLineImport(document, QStringLiteral("PointLineMis.lurender.json"));
    const QByteArray afterRoot = document.GetDraft(ROOT_GRAPH);
    const QByteArray afterManifest = document.GetDraft(COMPUTE_MANIFEST);
    workspace.Undo();
    CHECK(document.GetDraft(ROOT_GRAPH) == beforeRoot);
    CHECK(document.GetDraft(COMPUTE_MANIFEST) == beforeManifest);
    CHECK(document.GetFiles() == beforeFiles);
    workspace.Redo();
    CHECK(document.GetDraft(ROOT_GRAPH) == afterRoot);
    CHECK(document.GetDraft(COMPUTE_MANIFEST) == afterManifest);

    ReplaceRasterSubgraph(document, QStringLiteral("PointLineMis"));
    REQUIRE(workspace.Save() == true);
    RequireValidation(workspace);
}

TEST_CASE("Salesin and Jarosz configuration applies from the canvas Configurations menu with Properties hidden",
          "[editor][render-graph][point-line-configuration]")
{
    QTemporaryDir project;
    QWidget properties;
    RendererWorkspace workspace({FindTemplatePython(), {}, QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT)});
    workspace.SetProject(project.path(), 1);
    workspace.SetLivePreview(false);
    CustomizeTemplateBase(workspace);
    QWidget* inspector = workspace.TakeInspectorPanel(&properties);
    inspector->hide();
    properties.hide();
    workspace.resize(TEMPLATE_WORKSPACE_WIDTH, TEMPLATE_WORKSPACE_HEIGHT);
    workspace.show();
    RenderGraphDocument& document = workspace.GetDocument();
    const QByteArray beforeManifest = document.GetDraft(COMPUTE_MANIFEST);
    bool hasAppliedTemplate = false;
    QTimer::singleShot(0, &workspace, [&workspace, &hasAppliedTemplate]() {
        QMenu* menuOrNull = qobject_cast<QMenu*>(QApplication::activePopupWidget());
        REQUIRE(menuOrNull != nullptr);
        QAction* actionOrNull =
            menuOrNull->findChild<QAction*>(QStringLiteral("renderGraphApplyConfigurationTemplate"));
        REQUIRE(actionOrNull != nullptr);
        REQUIRE(actionOrNull->isEnabled() == true);
        menuOrNull->close();
        QTimer::singleShot(0, &workspace, [&hasAppliedTemplate]() {
            QDialog* dialogOrNull = qobject_cast<QDialog*>(QApplication::activeModalWidget());
            REQUIRE(dialogOrNull != nullptr);
            QComboBox* choiceOrNull =
                dialogOrNull->findChild<QComboBox*>(QStringLiteral("renderGraphConfigurationTemplate"));
            REQUIRE(choiceOrNull != nullptr);
            const int32 selected = choiceOrNull->findData(GetPointLineTemplate());
            REQUIRE(selected >= 0);
            choiceOrNull->setCurrentIndex(selected);
            QLineEdit* nameOrNull =
                dialogOrNull->findChild<QLineEdit*>(QStringLiteral("renderGraphTemplateConfiguration"));
            REQUIRE(nameOrNull != nullptr);
            CHECK(nameOrNull->text() == QStringLiteral("PointLineMis"));
            QDialogButtonBox* buttonsOrNull = dialogOrNull->findChild<QDialogButtonBox*>();
            REQUIRE(buttonsOrNull != nullptr);
            buttonsOrNull->button(QDialogButtonBox::Apply)->click();
            hasAppliedTemplate = true;
        });
        actionOrNull->trigger();
    });
    RenderGraphCanvas& canvas = workspace.GetCanvas();
    const QPoint position = PrepareBlankCanvasPoint(canvas);
    QContextMenuEvent event(QContextMenuEvent::Mouse, position, canvas.viewport()->mapToGlobal(position));
    QApplication::sendEvent(canvas.viewport(), &event);
    REQUIRE(hasAppliedTemplate == true);
    CHECK(inspector->isVisible() == false);
    CheckPointLineImport(document, QStringLiteral("PointLineMis.lurender.json"));
    workspace.Undo();
    CHECK(document.GetDraft(COMPUTE_MANIFEST) == beforeManifest);
    workspace.Redo();
    ReplaceRasterSubgraph(document, QStringLiteral("PointLineMis"));
    REQUIRE(workspace.Save() == true);
    RequireValidation(workspace);
}

TEST_CASE("Veach and Guibas and Salesin and Jarosz configurations apply to one package",
          "[editor][render-graph][point-line-configuration]")
{
    // Graph settings are package-wide. Both MIS templates once declared MIS_HEURISTIC with
    // different ranges, so the second import was rejected as a conflicting definition.
    QTemporaryDir project;
    RendererWorkspace workspace({FindTemplatePython(), {}, QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT)});
    workspace.SetProject(project.path(), 1);
    workspace.SetLivePreview(false);
    CustomizeTemplateBase(workspace);
    RenderGraphDocument& document = workspace.GetDocument();
    REQUIRE(workspace.ApplyConfigurationTemplate(QStringLiteral("Mis"), QStringLiteral("veach-guibas-mis")) == true);
    // Return to the root canvas, as the user does, so the second import makes its own library.
    REQUIRE(workspace.SelectNode(ROOT_GRAPH, QStringLiteral("Default"), QStringLiteral("output")) == true);
    REQUIRE(workspace.ApplyConfigurationTemplate(QStringLiteral("PointLineMis"), GetPointLineTemplate()) == true);
    const QByteArray manifest = document.GetDraft(COMPUTE_MANIFEST);
    CHECK(GetGraphSetting(manifest, QStringLiteral("MIS_HEURISTIC")) == 1);
    CHECK(GetGraphSetting(manifest, QStringLiteral("POINT_LINE_MIS_HEURISTIC")) == 0);
    CHECK(GetGraphSetting(manifest, QStringLiteral("MIS_POWER_EXPONENT")) == 2);
    CHECK(GetGraphSetting(manifest, QStringLiteral("POINT_LINE_MIS_POWER_EXPONENT")) == 2);
    CHECK(document.GetDraft(QStringLiteral("Mis.lurender.json")).isEmpty() == false);
    CheckPointLineImport(document, QStringLiteral("PointLineMis.lurender.json"));
}

namespace
{
/// Save the built-in package into project, then add unused shader sources until the package holds
/// fileCount files. Returns the number of files written by the save.
qsizetype PadSavedPackage(const QString& project, qsizetype fileCount)
{
    RendererWorkspace workspace({FindTemplatePython(), {}, QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT)});
    workspace.SetProject(project, 1);
    workspace.SetLivePreview(false);
    CustomizeTemplateBase(workspace);
    REQUIRE(workspace.Save() == true);
    const QDir root(workspace.GetDocument().GetPackageRoot());
    const qsizetype savedFiles = workspace.GetDocument().GetFiles().size();
    REQUIRE(root.mkpath(QStringLiteral("padding")) == true);
    for (qsizetype index = savedFiles; index < fileCount; ++index)
    {
        QFile padding(root.filePath(QStringLiteral("padding/padding_%1.slang").arg(index)));
        REQUIRE(padding.open(QIODevice::WriteOnly) == true);
        REQUIRE(padding.write("// Unused padding source.\n") > 0);
    }
    return savedFiles;
}
} // namespace

#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
TEST_CASE("The Reference window offers each saved library output, and a library capture needs a built generation",
          "[editor][render-graph][point-line-configuration][render-graph-capture]")
{
    QTemporaryDir project;
    RendererWorkspace workspace({FindTemplatePython(), {}, QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT)});
    workspace.SetProject(project.path(), 1);
    workspace.SetLivePreview(false);
    CustomizeTemplateBase(workspace);
    REQUIRE(workspace.ApplyConfigurationTemplate(QStringLiteral("PointLineMis"), GetPointLineTemplate()) == true);
    const RenderGraphCaptureTarget lines{QStringLiteral("PointLineMis.lurender.json"),
                                         QStringLiteral("PointLineMis"),
                                         QStringLiteral("lineSampling")};
    // Library captures rebuild a generation's saved sources, so an unsaved library is not offered yet.
    CHECK(workspace.GetCaptureTargets().contains(lines) == false);
    REQUIRE(workspace.Save() == true);
    const QVector<RenderGraphCaptureTarget> targets = workspace.GetCaptureTargets();
    const qsizetype index = targets.indexOf(lines);
    REQUIRE(index >= 0);
    for (const char* output : {"color", "pointSampling"})
    {
        INFO(output);
        CHECK(targets.contains(
                  RenderGraphCaptureTarget{lines.Library, lines.Configuration, QString::fromLatin1(output)}) == true);
    }

    ReferenceCaptureWindow window(nullptr);
    window.SetProjectGraph(&workspace);
    QComboBox* graphs = window.findChild<QComboBox*>(QStringLiteral("referenceGraphTarget"));
    REQUIRE(graphs != nullptr);
    REQUIRE(graphs->count() == targets.size() + 1);
    CHECK(graphs->itemText(CAPTURE_GRAPH_VIEWPORT_INDEX) == QStringLiteral("Viewport output"));
    CHECK(graphs->itemText(static_cast<int>(index) + CAPTURE_GRAPH_VIEWPORT_INDEX + 1) == lines.GetLabel());

    // Without a built generation there are no saved sources to rebuild; the failure says how to make one.
    RenderGraphLibraryCapture* capture = workspace.GetLibraryCaptureOrNull();
    REQUIRE(capture != nullptr);
    capture->Request(QByteArray("unbuilt generation"), lines);
    CHECK(capture->GetState() == LibraryCaptureState::Failed);
    CHECK(capture->GetError().contains(QStringLiteral("Choose Build & Preview in the Render Graph document")) == true);
}
#endif

TEST_CASE("A template applies to a package with more sources than the editor's former 64-file limit",
          "[editor][render-graph][point-line-configuration]")
{
    // A package that already holds several templates passed 64 files, the old editor-only limit,
    // although the CLI builds it. The editor now admits what the CLI admits.
    constexpr qsizetype PACKAGE_FILES = 100;
    QTemporaryDir project;
    static_cast<void>(PadSavedPackage(project.path(), PACKAGE_FILES));
    RendererWorkspace workspace({FindTemplatePython(), {}, QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT)});
    workspace.SetProject(project.path(), 2);
    workspace.SetLivePreview(false);
    REQUIRE(workspace.IsBuiltIn() == false);
    REQUIRE(workspace.GetDocument().GetFiles().size() == PACKAGE_FILES);
    INFO(workspace.GetStatusText().toStdString());
    REQUIRE(workspace.ApplyConfigurationTemplate(QStringLiteral("PointLineMis"), GetPointLineTemplate()) == true);
    CheckPointLineImport(workspace.GetDocument(), QStringLiteral("PointLineMis.lurender.json"));
}

TEST_CASE("One-more-vertex imports beyond the former artifact and source ceilings in one undo step",
          "[editor][render-graph][template-budget]")
{
    constexpr qsizetype EXISTING_FILES = 132;
    constexpr qsizetype EXISTING_PROGRAMS = 60;
    QTemporaryDir project;
    static_cast<void>(PadSavedPackage(project.path(), EXISTING_FILES));
    RendererWorkspace workspace({FindTemplatePython(), {}, QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT)});
    workspace.SetProject(project.path(), 2);
    workspace.SetLivePreview(false);
    RenderGraphDocument& document = workspace.GetDocument();
    QJsonObject manifest = QJsonDocument::fromJson(document.GetDraft(COMPUTE_MANIFEST)).object();
    QJsonArray programs = manifest.value(QStringLiteral("programs")).toArray();
    while (programs.size() < EXISTING_PROGRAMS)
    {
        QJsonObject program = programs.at(0).toObject();
        program.insert(QStringLiteral("id"), QStringLiteral("LibraryProgram%1").arg(programs.size()));
        programs.append(program);
    }
    manifest.insert(QStringLiteral("programs"), programs);
    QJsonObject budgets = manifest.value(QStringLiteral("budgets")).toObject();
    budgets.insert(QStringLiteral("programs"), EXISTING_PROGRAMS);
    manifest.insert(QStringLiteral("budgets"), budgets);
    REQUIRE(document.SetText(COMPUTE_MANIFEST, EncodeCanonicalJson(manifest)) == RenderGraphDocumentStatus::Ok);
    const QByteArray beforeManifest = document.GetDraft(COMPUTE_MANIFEST);
    const QStringList beforeFiles = document.GetFiles();
    const QString configuration = QStringLiteral("OneMoreVertexNee");
    const QString identity = QStringLiteral("one-more-vertex-nee");
    RenderGraphTemplateBudgetIncrease budget;
    QString error;
    CHECK(document.ApplyConfigurationTemplate(ROOT_GRAPH, configuration, identity, error, {}, &budget) ==
          RenderGraphDocumentStatus::Capacity);
    REQUIRE(budget.RequiredPrograms > EXISTING_PROGRAMS);
    CHECK(document.GetDraft(COMPUTE_MANIFEST) == beforeManifest);
    CHECK(document.GetFiles() == beforeFiles);
    budget.ApprovedPrograms = budget.RequiredPrograms;
    INFO(error.toStdString());
    REQUIRE(document.ApplyConfigurationTemplate(ROOT_GRAPH, configuration, identity, error, {}, &budget) ==
            RenderGraphDocumentStatus::Ok);
    const QByteArray afterManifest = document.GetDraft(COMPUTE_MANIFEST);
    const QStringList afterFiles = document.GetFiles();
    CHECK(afterFiles.size() > EXISTING_FILES);
    REQUIRE(document.Undo() == true);
    CHECK(document.GetDraft(COMPUTE_MANIFEST) == beforeManifest);
    CHECK(document.GetFiles() == beforeFiles);
    REQUIRE(document.Redo() == true);
    CHECK(document.GetDraft(COMPUTE_MANIFEST) == afterManifest);
    REQUIRE(workspace.Save() == true);
    RenderGraphDocument reopened;
    REQUIRE(reopened.Load(document.GetPackageRoot(), ROOT_GRAPH) == RenderGraphDocumentStatus::Ok);
    CHECK(reopened.GetDraft(COMPUTE_MANIFEST) == afterManifest);
    CHECK(reopened.GetFiles() == afterFiles);
}

TEST_CASE("A template that does not fit the package names the counts and its repair works",
          "[editor][render-graph][point-line-configuration]")
{
    // Veach and Guibas adds its library graph and four sources; the point-and-line template needs its library
    // graph and five more. Start eight files below the limit so the second template does not fit until the
    // first is removed by following the message.
    constexpr qsizetype ROOM_BELOW_LIMIT = 8;
    QTemporaryDir project;
    const qsizetype paddedFiles = static_cast<qsizetype>(RenderGraphDocument::MAX_FILES) - ROOM_BELOW_LIMIT;
    static_cast<void>(PadSavedPackage(project.path(), paddedFiles));
    RendererWorkspace workspace({FindTemplatePython(), {}, QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT)});
    workspace.SetProject(project.path(), 2);
    workspace.SetLivePreview(false);
    RenderGraphDocument& document = workspace.GetDocument();
    REQUIRE(document.GetFiles().size() == paddedFiles);
    const QStringList packageFiles = document.GetFiles();
    REQUIRE(workspace.ApplyConfigurationTemplate(QStringLiteral("Mis"), QStringLiteral("veach-guibas-mis")) == true);
    REQUIRE(workspace.Save() == true);
    REQUIRE(workspace.SelectNode(ROOT_GRAPH, QStringLiteral("Default"), QStringLiteral("output")) == true);
    const QStringList beforeFiles = document.GetFiles();
    const QByteArray beforeManifest = document.GetDraft(COMPUTE_MANIFEST);
    CHECK(workspace.ApplyConfigurationTemplate(QStringLiteral("PointLineMis"), GetPointLineTemplate()) == false);
    const QString status = workspace.GetStatusText();
    INFO(status.toStdString());
    CHECK(status.contains(QStringLiteral("Template salesin-jarosz-lines needs")) == true);
    CHECK(status.contains(QStringLiteral("but this package already has %1 of its %2 files")
                              .arg(beforeFiles.size())
                              .arg(RenderGraphDocument::MAX_FILES)) == true);
    CHECK(status.contains(QStringLiteral("choose Delete Subgraph and Library")) == true);
    CHECK(status.contains(QStringLiteral("Project Explorer")) == false);
    CHECK(status.count(QStringLiteral("The draft was preserved.")) == 1);
    CHECK(document.GetFiles() == beforeFiles);
    CHECK(document.GetDraft(COMPUTE_MANIFEST) == beforeManifest);

    // The repair the message names is one action on the template's Subgraph node: it deletes the node, the
    // library graph and every file the template added, and nothing that the package had before.
    REQUIRE(workspace.SelectNode(ROOT_GRAPH, QStringLiteral("Default"), QStringLiteral("Mis")) == true);
    REQUIRE(workspace.RemoveSelectedSubgraphLibrary() == true);
    INFO(workspace.GetStatusText().toStdString());
    CHECK(workspace.GetStatusText().contains(QStringLiteral("Deleted Subgraph Mis with Mis.lurender.json, 4 shader "
                                                            "programs and 4 source files")) == true);
    CHECK(document.GetFiles() == packageFiles);
    CHECK(document.GetDraft(COMPUTE_MANIFEST).contains("VeachMis") == false);
    // Undo restores the template; Redo removes it again.
    REQUIRE(document.Undo() == true);
    CHECK(document.GetFiles() == beforeFiles);
    CHECK(document.GetDraft(COMPUTE_MANIFEST) == beforeManifest);
    REQUIRE(document.Redo() == true);
    CHECK(document.GetFiles() == packageFiles);
    REQUIRE(workspace.SelectNode(ROOT_GRAPH, QStringLiteral("Default"), QStringLiteral("output")) == true);
    REQUIRE(workspace.ApplyConfigurationTemplate(QStringLiteral("PointLineMis"), GetPointLineTemplate()) == true);
    CheckPointLineImport(document, QStringLiteral("PointLineMis.lurender.json"));
    REQUIRE(workspace.Save() == true);
    CHECK(QFileInfo::exists(QDir(document.GetPackageRoot()).filePath(QStringLiteral("Mis.lurender.json"))) == false);
    CHECK(QDir(document.GetPackageRoot()).exists(QStringLiteral("veach_guibas_mis/main_shaders/shade.lusl")) == false);
}

TEST_CASE("Delete Subgraph and Library is on a Subgraph node's canvas menu with Properties hidden",
          "[editor][render-graph][point-line-configuration][library-removal]")
{
    QTemporaryDir project;
    RendererWorkspace workspace({FindTemplatePython(), {}, QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT)});
    workspace.SetProject(project.path(), 1);
    workspace.SetLivePreview(false);
    CustomizeTemplateBase(workspace);
    RenderGraphDocument& document = workspace.GetDocument();
    const QStringList files = document.GetFiles();
    REQUIRE(workspace.ApplyConfigurationTemplate(QStringLiteral("Mis"), QStringLiteral("veach-guibas-mis")) == true);
    REQUIRE(workspace.SelectNode(ROOT_GRAPH, QStringLiteral("Default"), QStringLiteral("Mis")) == true);
    workspace.resize(TEMPLATE_WORKSPACE_WIDTH, TEMPLATE_WORKSPACE_HEIGHT);
    workspace.show();
    QWidget* propertiesOrNull = workspace.findChild<QWidget*>(QStringLiteral("renderGraphProperties"));
    REQUIRE(propertiesOrNull != nullptr);
    propertiesOrNull->hide();
    QCoreApplication::processEvents();
    RenderGraphCanvas& canvas = workspace.GetCanvas();
    REQUIRE(canvas.GetFile() == ROOT_GRAPH);
    REQUIRE(canvas.HasNode(QStringLiteral("Mis")) == true);
    bool isEnabled = false;
    QTimer::singleShot(0, &canvas, [&isEnabled]() {
        QMenu* menuOrNull = qobject_cast<QMenu*>(QApplication::activePopupWidget());
        REQUIRE(menuOrNull != nullptr);
        QAction* removeOrNull =
            menuOrNull->findChild<QAction*>(QStringLiteral("renderGraphRemoveSubgraphLibraryAction"));
        REQUIRE(removeOrNull != nullptr);
        isEnabled = removeOrNull->isEnabled();
        menuOrNull->close();
        removeOrNull->trigger();
    });
    const QPoint point = canvas.mapFromScene(canvas.GetNodePosition(QStringLiteral("Mis")) + QPointF(20, 10));
    QContextMenuEvent context(QContextMenuEvent::Mouse, point, canvas.viewport()->mapToGlobal(point));
    QApplication::sendEvent(canvas.viewport(), &context);
    INFO(workspace.GetStatusText().toStdString());
    CHECK(isEnabled == true);
    CHECK(canvas.HasNode(QStringLiteral("Mis")) == false);
    CHECK(document.GetFiles() == files);
    CHECK(workspace.GetStatusText().contains(QStringLiteral("Deleted Subgraph Mis")) == true);
    workspace.Undo();
    CHECK(canvas.HasNode(QStringLiteral("Mis")) == true);
    CHECK(document.GetFiles().contains(QStringLiteral("Mis.lurender.json")) == true);
    // Any other node reports why it has no library where the user acted.
    REQUIRE(workspace.SelectNode(ROOT_GRAPH, QStringLiteral("Default"), QStringLiteral("output")) == true);
    CHECK(workspace.RemoveSelectedSubgraphLibrary() == false);
    CHECK(workspace.GetStatusText().contains(QStringLiteral("Select one Subgraph node")) == true);
    CHECK(document.GetFiles().contains(QStringLiteral("Mis.lurender.json")) == true);
}

TEST_CASE("Compute ray-tracing import extends a shared ray technique and numbers around conflicting edits",
          "[editor][render-graph][compute-configuration]")
{
    QTemporaryDir project;
    RendererWorkspace workspace({});
    workspace.SetProject(project.path(), 1);
    tests::SetTemplateAuthoringProfiles(workspace.GetDocument());
    workspace.SetLivePreview(false);
    RenderGraphDocument& document = workspace.GetDocument();
    QString error;
    REQUIRE(
        document.ApplyConfigurationTemplate(ROOT_GRAPH, QStringLiteral("Restir"), QStringLiteral("restir-di"), error) ==
        RenderGraphDocumentStatus::Ok);
    QJsonObject manifest = QJsonDocument::fromJson(document.GetDraft(COMPUTE_MANIFEST)).object();
    QJsonArray techniques = manifest.value(QStringLiteral("techniques")).toArray();
    QJsonObject original;
    qsizetype rayIndex = -1;
    for (qsizetype index = 0; index < techniques.size(); ++index)
    {
        if (techniques.at(index).toObject().value(QStringLiteral("id")) ==
            QStringLiteral("RendererTriangles.RayTracing"))
        {
            rayIndex = index;
            original = techniques.at(index).toObject();
        }
    }
    REQUIRE(rayIndex >= 0);
    const auto setInterface = [&document, &manifest, &techniques, &original, rayIndex](const QJsonObject& interface) {
        QJsonObject technique = original;
        technique.insert(QStringLiteral("scene_interface"), interface);
        techniques.replace(rayIndex, technique);
        manifest.insert(QStringLiteral("techniques"), techniques);
        REQUIRE(document.SetText(COMPUTE_MANIFEST, EncodeCanonicalJson(manifest)) == RenderGraphDocumentStatus::Ok);
    };
    QJsonObject interface = original.value(QStringLiteral("scene_interface")).toObject();
    SECTION("budgets rise and callbacks remain")
    {
        // The authored surface budget is above the template's nine glass-chain queries, so it is kept
        // while the missing visibility budget rises.
        constexpr int32 AUTHORED_SURFACE_QUERIES = 12;
        interface.insert(QStringLiteral("surface_queries"), AUTHORED_SURFACE_QUERIES);
        interface.insert(QStringLiteral("visibility_queries"), 0);
        setInterface(interface);
        REQUIRE(document.ApplyConfigurationTemplate(ROOT_GRAPH, QStringLiteral("Compute"), COMPUTE_TEMPLATE, error) ==
                RenderGraphDocumentStatus::Ok);
        const QJsonObject merged = FindRayTechnique(document.GetDraft(COMPUTE_MANIFEST));
        for (const QString& stage :
             {QStringLiteral("ray_generation"), QStringLiteral("miss"), QStringLiteral("closest_hit")})
        {
            CHECK(merged.value(stage) == original.value(stage));
        }
        const QJsonObject mergedInterface = merged.value(QStringLiteral("scene_interface")).toObject();
        CHECK(mergedInterface.value(QStringLiteral("payload")) == interface.value(QStringLiteral("payload")));
        CHECK(mergedInterface.value(QStringLiteral("surface_queries")).toInt() == AUTHORED_SURFACE_QUERIES);
        CHECK(mergedInterface.value(QStringLiteral("visibility_queries")).toInt() == 1);
        return;
    }
    SECTION("unsupported scene interface version")
    {
        interface.insert(QStringLiteral("version"), 2);
        setInterface(interface);
    }
    SECTION("authored hit record source")
    {
        REQUIRE(document.ApplyConfigurationTemplate(ROOT_GRAPH, QStringLiteral("First"), COMPUTE_TEMPLATE, error) ==
                RenderGraphDocumentStatus::Ok);
        const QString header = QStringLiteral("compute_ray_tracing/main_shaders/hit_record.luslh");
        REQUIRE(document.SetText(header, document.GetDraft(header) + QByteArray("\n// Authored edit.\n")) ==
                RenderGraphDocumentStatus::Ok);
        const QByteArray edited = document.GetDraft(header);
        constexpr int32 APPROVED_PROGRAMS = 64;
        RenderGraphTemplateBudgetIncrease budget;
        budget.ApprovedPrograms = APPROVED_PROGRAMS;
        REQUIRE(document.ApplyConfigurationTemplate(ROOT_GRAPH,
                                                    QStringLiteral("Compute"),
                                                    COMPUTE_TEMPLATE,
                                                    error,
                                                    {},
                                                    &budget) == RenderGraphDocumentStatus::Ok);
        // An edited include moves the kernels that include it to the numbered copy.
        CHECK(document.GetDraft(header) == edited);
        CHECK(document.GetDraft(QStringLiteral("compute_ray_tracing_2/main_shaders/hit_record.luslh"))
                  .contains("Authored edit") == false);
        CHECK(document.GetDraft(QStringLiteral("Compute.lurender.json")).contains("ComputeRay2Shade") == true);
        return;
    }
    const QByteArray beforeRoot = document.GetDraft(ROOT_GRAPH);
    const QByteArray beforeManifest = document.GetDraft(COMPUTE_MANIFEST);
    const QStringList beforeFiles = document.GetFiles();
    CHECK(document.ApplyConfigurationTemplate(ROOT_GRAPH, QStringLiteral("Compute"), COMPUTE_TEMPLATE, error) ==
          RenderGraphDocumentStatus::Conflict);
    CHECK(error.contains(QStringLiteral("preserved")) == true);
    CHECK(document.GetDraft(ROOT_GRAPH) == beforeRoot);
    CHECK(document.GetDraft(COMPUTE_MANIFEST) == beforeManifest);
    CHECK(document.GetFiles() == beforeFiles);
}

namespace
{
QJsonObject MakeBoolSetting(const QString& identity)
{
    return QJsonObject{{QStringLiteral("id"), identity},
                       {QStringLiteral("label"), identity},
                       {QStringLiteral("type"), QStringLiteral("Bool")},
                       {QStringLiteral("value"), true}};
}

QStringList GetSettingIdentities(const QJsonObject& manifest)
{
    QStringList identities;
    for (const QJsonValueConstRef value : manifest.value(QStringLiteral("settings")).toArray())
    {
        identities.append(value.toObject().value(QStringLiteral("id")).toString());
    }
    return identities;
}
} // namespace

TEST_CASE("Template settings beyond the editor limit offer removal of settings no shader uses",
          "[editor][render-graph][template-settings]")
{
    // The manifest is full: one authored setting is named by a shader, every other one is unused.
    QJsonArray authored;
    for (int32 index = 0; index < LUDUS_EDITOR_MAX_SETTINGS; ++index)
    {
        authored.append(MakeBoolSetting(QStringLiteral("AUTHORED_%1").arg(index)));
    }
    QJsonObject manifest{{QStringLiteral("settings"), authored}};
    const QJsonObject before = manifest;
    const QJsonArray additions{MakeBoolSetting(QStringLiteral("TEMPLATE_A")),
                               MakeBoolSetting(QStringLiteral("TEMPLATE_B"))};
    RenderGraphSnapshot snapshot;
    // Only whole identifiers in shader sources are uses: AUTHORED_1x, AUTHORED_10 and graph text are not.
    snapshot.Files.insert(QStringLiteral("shaders/shade.slang"),
                          "bool Shade() { return AUTHORED_0 && TEMPLATE_A; } // AUTHORED_1x");
    snapshot.Files.insert(QStringLiteral("main.lurender.json"), "{\"note\": \"AUTHORED_2\"}");
    QString error;

    // Without a request, the message names the settings to remove and the draft is unchanged.
    CHECK(MergeTemplateSettings(snapshot, manifest, additions, QStringLiteral("Large"), error, nullptr) ==
          RenderGraphDocumentStatus::Capacity);
    CHECK(error.contains(QStringLiteral("No shader uses AUTHORED_1, AUTHORED_2,")) == true);
    CHECK(error.contains(QStringLiteral("AUTHORED_0,")) == false);
    CHECK(error.count(QStringLiteral("The draft was preserved.")) == 1);
    CHECK(manifest == before);

    // A request reports the removable settings without removing any of them.
    RenderGraphTemplateBudgetIncrease request;
    CHECK(MergeTemplateSettings(snapshot, manifest, additions, QStringLiteral("Large"), error, &request) ==
          RenderGraphDocumentStatus::Capacity);
    CHECK(request.RequiredSettings == LUDUS_EDITOR_MAX_SETTINGS + 2);
    CHECK(request.UnusedSettings.size() == LUDUS_EDITOR_MAX_SETTINGS - 1);
    CHECK(request.UnusedSettings.contains(QStringLiteral("AUTHORED_0")) == false);
    CHECK(request.UnusedSettings.contains(QStringLiteral("TEMPLATE_B")) == false);
    CHECK(manifest == before);

    // A partial approval removes nothing and asks again.
    request.ApprovedSettingRemovals = request.UnusedSettings.mid(0, 1);
    CHECK(MergeTemplateSettings(snapshot, manifest, additions, QStringLiteral("Large"), error, &request) ==
          RenderGraphDocumentStatus::Capacity);
    CHECK(manifest == before);

    // Approval removes exactly the reported settings; used and template settings stay.
    request.ApprovedSettingRemovals = request.UnusedSettings;
    REQUIRE(MergeTemplateSettings(snapshot, manifest, additions, QStringLiteral("Large"), error, &request) ==
            RenderGraphDocumentStatus::Ok);
    CHECK(GetSettingIdentities(manifest) ==
          QStringList{QStringLiteral("AUTHORED_0"), QStringLiteral("TEMPLATE_A"), QStringLiteral("TEMPLATE_B")});

    // When every authored setting is used, no removal can help and the message says what to do instead.
    QString uses;
    for (int32 index = 0; index < LUDUS_EDITOR_MAX_SETTINGS; ++index)
    {
        uses += QStringLiteral("AUTHORED_%1;\n").arg(index);
    }
    snapshot.Files.insert(QStringLiteral("shaders/uses.slang"), uses.toUtf8());
    manifest = before;
    RenderGraphTemplateBudgetIncrease blocked;
    CHECK(MergeTemplateSettings(snapshot, manifest, additions, QStringLiteral("Large"), error, &blocked) ==
          RenderGraphDocumentStatus::Capacity);
    CHECK(blocked.UnusedSettings.isEmpty() == true);
    CHECK(error.contains(QStringLiteral("only 0 of them are unused")) == true);
    CHECK(error.contains(QStringLiteral("Delete settings or configurations")) == true);
    CHECK(manifest == before);
}

TEST_CASE("Canvas template picker offers to remove unused settings that block a template",
          "[editor][render-graph][template-settings]")
{
    const bool shouldApprove = GENERATE(false, true);
    QTemporaryDir project;
    QWidget properties;
    RendererWorkspace workspace({FindTemplatePython(), {}, QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT)});
    workspace.SetProject(project.path(), 1);
    workspace.SetLivePreview(false);
    CustomizeTemplateBase(workspace);
    QWidget* inspector = workspace.TakeInspectorPanel(&properties);
    inspector->hide();
    properties.hide();
    workspace.show();
    RenderGraphDocument& document = workspace.GetDocument();
    QJsonObject manifest = QJsonDocument::fromJson(document.GetDraft(COMPUTE_MANIFEST)).object();
    QJsonArray settings = manifest.value(QStringLiteral("settings")).toArray();
    while (settings.size() < LUDUS_EDITOR_MAX_SETTINGS)
    {
        settings.append(MakeBoolSetting(QStringLiteral("STALE_%1").arg(settings.size())));
    }
    manifest.insert(QStringLiteral("settings"), settings);
    REQUIRE(document.SetText(COMPUTE_MANIFEST, EncodeCanonicalJson(manifest)) == RenderGraphDocumentStatus::Ok);
    const QByteArray beforeManifest = document.GetDraft(COMPUTE_MANIFEST);
    const QByteArray beforeRoot = document.GetDraft(ROOT_GRAPH);
    const QStringList beforeFiles = document.GetFiles();
    QTimer::singleShot(0, &workspace, [&workspace, shouldApprove]() {
        QMenu* menuOrNull = qobject_cast<QMenu*>(QApplication::activePopupWidget());
        REQUIRE(menuOrNull != nullptr);
        QAction* actionOrNull =
            menuOrNull->findChild<QAction*>(QStringLiteral("renderGraphApplyConfigurationTemplate"));
        REQUIRE(actionOrNull != nullptr);
        menuOrNull->close();
        QTimer::singleShot(0, &workspace, [&workspace, shouldApprove]() {
            QDialog* dialogOrNull = qobject_cast<QDialog*>(QApplication::activeModalWidget());
            REQUIRE(dialogOrNull != nullptr);
            QComboBox* choiceOrNull =
                dialogOrNull->findChild<QComboBox*>(QStringLiteral("renderGraphConfigurationTemplate"));
            REQUIRE(choiceOrNull != nullptr);
            choiceOrNull->setCurrentIndex(choiceOrNull->findData(QStringLiteral("veach-guibas-mis")));
            QTimer::singleShot(0, &workspace, [shouldApprove]() {
                QMessageBox* confirmationOrNull = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
                REQUIRE(confirmationOrNull != nullptr);
                CHECK(confirmationOrNull->objectName() == QStringLiteral("renderGraphTemplateSettingsConfirmation"));
                CHECK(confirmationOrNull->text().contains(QStringLiteral("STALE_0")) == true);
                CHECK(confirmationOrNull->defaultButton() == confirmationOrNull->button(QMessageBox::Cancel));
                if (shouldApprove == true)
                {
                    for (QAbstractButton* button : confirmationOrNull->buttons())
                    {
                        if (confirmationOrNull->buttonRole(button) == QMessageBox::AcceptRole)
                        {
                            button->click();
                            return;
                        }
                    }
                    FAIL("Remove and apply button is missing");
                }
                else
                {
                    confirmationOrNull->button(QMessageBox::Cancel)->click();
                }
            });
            QDialogButtonBox* buttonsOrNull = dialogOrNull->findChild<QDialogButtonBox*>();
            REQUIRE(buttonsOrNull != nullptr);
            buttonsOrNull->button(QDialogButtonBox::Apply)->click();
            CHECK(dialogOrNull->isVisible() == (shouldApprove == false));
            dialogOrNull->reject();
        });
        actionOrNull->trigger();
    });
    RenderGraphCanvas& canvas = workspace.GetCanvas();
    const QPoint position = PrepareBlankCanvasPoint(canvas);
    QContextMenuEvent context(QContextMenuEvent::Mouse, position, canvas.viewport()->mapToGlobal(position));
    QApplication::sendEvent(canvas.viewport(), &context);
    if (shouldApprove == true)
    {
        const QByteArray afterManifest = document.GetDraft(COMPUTE_MANIFEST);
        const QStringList identities = GetSettingIdentities(QJsonDocument::fromJson(afterManifest).object());
        CHECK(identities.filter(QStringLiteral("STALE_")).isEmpty() == true);
        CHECK(identities.contains(QStringLiteral("MIS_HEURISTIC")) == true);
        CHECK(identities.size() <= LUDUS_EDITOR_MAX_SETTINGS);
        workspace.Undo();
        CHECK(document.GetDraft(COMPUTE_MANIFEST) == beforeManifest);
        CHECK(document.GetDraft(ROOT_GRAPH) == beforeRoot);
        CHECK(document.GetFiles() == beforeFiles);
        workspace.Redo();
        CHECK(document.GetDraft(COMPUTE_MANIFEST) == afterManifest);
    }
    else
    {
        CHECK(document.GetDraft(COMPUTE_MANIFEST) == beforeManifest);
        CHECK(document.GetDraft(ROOT_GRAPH) == beforeRoot);
        CHECK(document.GetFiles() == beforeFiles);
    }
}

TEST_CASE("Guided FG imports its complete photon graph and undoes the insertion", "[editor][render-graph][guided-fg]")
{
    QTemporaryDir project;
    RendererWorkspace workspace({FindTemplatePython(), {}, QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT)});
    workspace.SetProject(project.path(), 1);
    workspace.SetLivePreview(false);
    CustomizeTemplateBase(workspace);
    RenderGraphDocument& document = workspace.GetDocument();
    const QByteArray before = document.GetDraft(COMPUTE_MANIFEST);
    REQUIRE(workspace.ApplyConfigurationTemplate(QStringLiteral("Photons"), QStringLiteral("guided-restir-fg-plus")) ==
            true);
    const QByteArray library = document.GetDraft(QStringLiteral("Photons.lurender.json"));
    CHECK(library.count("\"ComputePipeline\"") == 10);
    CHECK(library.count("\"Buffer\"") > 5);
    CHECK(library.contains("GuidedRestirFgPlusTracePhotons") == true);
    for (const QString& name : {QStringLiteral("core"),
                                QStringLiteral("storage"),
                                QStringLiteral("projection"),
                                QStringLiteral("path_evaluation"),
                                QStringLiteral("caustic_evaluation"),
                                QStringLiteral("transport")})
        CHECK(document.GetDraft(QStringLiteral("guided_restir_fg_plus/main_shaders/") + name + QStringLiteral(".luslh"))
                  .isEmpty() == false);
    CHECK(document.GetDraft(COMPUTE_MANIFEST).contains("FG_PHOTON_PATHS") == true);
    workspace.Undo();
    CHECK(document.GetDraft(COMPUTE_MANIFEST) == before);
    workspace.Redo();
    CHECK(document.GetDraft(QStringLiteral("Photons.lurender.json")) == library);
    ReplaceRasterSubgraph(document, QStringLiteral("Photons"));
    REQUIRE(workspace.Save() == true);
    RequireValidation(workspace);
}

TEST_CASE("Guided FG is created from the graph picker with Properties hidden", "[editor][render-graph][guided-fg]")
{
    QTemporaryDir project;
    REQUIRE(project.isValid() == true);
    QWidget properties;
    RendererWorkspace workspace({FindTemplatePython(), {}, QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT)});
    workspace.SetProject(project.path(), 1);
    workspace.SetLivePreview(false);
    QWidget* inspector = workspace.TakeInspectorPanel(&properties);
    REQUIRE(inspector != nullptr);
    inspector->hide();
    properties.hide();
    workspace.show();
    CreateGraphFromPicker(workspace, QStringLiteral("guided-restir-fg-plus"));
    RenderGraphDocument& document = workspace.GetDocument();
    CHECK(document.GetDraft(QStringLiteral("library.lurender.json")).count("\"ComputePipeline\"") == 10);
    CHECK(document.GetDraft(QStringLiteral("main_shaders/photons.lusl")).contains("TracePhotons") == true);
    CHECK(document.GetDraft(COMPUTE_MANIFEST).contains("FG_PHOTON_PATHS") == true);
    RequireValidation(workspace);
}

TEST_CASE("One-more-vertex template is available from the editor picker with comparison exports",
          "[editor][render-graph][one-more-vertex-nee]")
{
    QTemporaryDir project;
    REQUIRE(project.isValid() == true);
    RendererWorkspace workspace({FindTemplatePython(), {}, QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT)});
    workspace.SetProject(project.path(), 1);
    workspace.SetLivePreview(false);
    workspace.show();
    CreateGraphFromPicker(workspace, QStringLiteral("one-more-vertex-nee"));
    RenderGraphDocument& document = workspace.GetDocument();
    const QByteArray library = document.GetDraft(QStringLiteral("library.lurender.json"));
    CHECK(library.count("\"ComputeBvh\"") == 4);
    CHECK(library.contains("hierarchy") == true);
    CHECK(library.contains("GeometryOnly") == true);
    CHECK(library.contains("BsdfOnly") == true);
    CHECK(document.GetDraft(ROOT_GRAPH).count("\"Accumulate\"") == 3);
    CHECK(document.GetDraft(COMPUTE_MANIFEST).contains("OMV_OUTPUT_COMPONENT") == true);
    RequireValidation(workspace);
}

TEST_CASE("One-more-vertex configuration imports its hierarchy, editable closure and settings transactionally",
          "[editor][render-graph][one-more-vertex-nee]")
{
    QTemporaryDir project;
    RendererWorkspace workspace({FindTemplatePython(), {}, QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT)});
    workspace.SetProject(project.path(), 1);
    workspace.SetLivePreview(false);
    CustomizeTemplateBase(workspace);
    RenderGraphDocument& document = workspace.GetDocument();
    const QByteArray originalManifest = document.GetDraft(COMPUTE_MANIFEST);
    REQUIRE(workspace.ApplyConfigurationTemplate(QStringLiteral("Indirect"), QStringLiteral("one-more-vertex-nee")) ==
            true);
    const QByteArray library = document.GetDraft(QStringLiteral("Indirect.lurender.json"));
    for (const char* program : {"OneMoreVertexNeePrepare",
                                "OneMoreVertexNeeShade",
                                "OneMoreVertexNeeGeometryOnly",
                                "OneMoreVertexNeeBsdfOnly"})
    {
        INFO(program);
        CHECK(library.contains(program) == true);
    }
    for (const QString& source : {QStringLiteral("prepare.lusl"),
                                  QStringLiteral("statistics.luslh"),
                                  QStringLiteral("geometry_sampling.luslh"),
                                  QStringLiteral("shade.lusl")})
    {
        CHECK(document.GetDraft(QStringLiteral("one_more_vertex_nee/main_shaders/") + source).isEmpty() == false);
    }
    CHECK(document.GetDraft(COMPUTE_MANIFEST).contains("OMV_DEFENSIVE_WEIGHT") == true);
    workspace.Undo();
    CHECK(document.GetDraft(COMPUTE_MANIFEST) == originalManifest);
    workspace.Redo();
    CHECK(document.GetDraft(COMPUTE_MANIFEST).contains("OMV_DEFENSIVE_WEIGHT") == true);
    RequireValidation(workspace);
}

TEST_CASE("Light Transformer snippet applies from Quick Add on the canvas with Properties hidden",
          "[editor][render-graph][light-transformer-template]")
{
    QTemporaryDir project;
    QWidget properties;
    RendererWorkspace workspace({FindTemplatePython(), {}, QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT)});
    workspace.SetProject(project.path(), 1);
    workspace.SetLivePreview(false);
    CustomizeTemplateBase(workspace);
    QWidget* inspector = workspace.TakeInspectorPanel(&properties);
    inspector->hide();
    properties.hide();
    workspace.resize(TEMPLATE_WORKSPACE_WIDTH, TEMPLATE_WORKSPACE_HEIGHT);
    workspace.show();
    RenderGraphDocument& document = workspace.GetDocument();
    const QByteArray beforeRoot = document.GetDraft(ROOT_GRAPH);
    const QByteArray beforeManifest = document.GetDraft(COMPUTE_MANIFEST);
    const QStringList beforeFiles = document.GetFiles();
    RenderGraphQuickAdd* paletteOrNull =
        workspace.findChild<RenderGraphQuickAdd*>(QStringLiteral("renderGraphQuickAdd"));
    REQUIRE(paletteOrNull != nullptr);
    paletteOrNull->SetRecent({});
    paletteOrNull->SetPinned({});
    QString offeredConfiguration;
    QTimer::singleShot(0, &workspace, [&offeredConfiguration]() {
        QDialog* dialogOrNull = qobject_cast<QDialog*>(QApplication::activeModalWidget());
        REQUIRE(dialogOrNull != nullptr);
        QComboBox* choiceOrNull =
            dialogOrNull->findChild<QComboBox*>(QStringLiteral("renderGraphConfigurationTemplate"));
        REQUIRE(choiceOrNull != nullptr);
        CHECK(choiceOrNull->currentData().toString() == QStringLiteral("light-transformer"));
        QLineEdit* nameOrNull = dialogOrNull->findChild<QLineEdit*>(QStringLiteral("renderGraphTemplateConfiguration"));
        REQUIRE(nameOrNull != nullptr);
        offeredConfiguration = nameOrNull->text();
        QDialogButtonBox* buttonsOrNull = dialogOrNull->findChild<QDialogButtonBox*>();
        REQUIRE(buttonsOrNull != nullptr);
        buttonsOrNull->button(QDialogButtonBox::Apply)->click();
        CHECK(dialogOrNull->isVisible() == false);
        dialogOrNull->reject();
    });
    REQUIRE(workspace.ShowQuickAdd(QPointF(0.0, 0.0)) == true);
    QLineEdit* searchOrNull = paletteOrNull->findChild<QLineEdit*>(QStringLiteral("renderGraphQuickAddSearch"));
    REQUIRE(searchOrNull != nullptr);
    searchOrNull->setText(QStringLiteral("light transformer"));
    paletteOrNull->SetKind(RenderGraphQuickAddKind::Snippets);
    REQUIRE(paletteOrNull->GetHighlightedKey() == QStringLiteral("snippet:light-transformer"));
    REQUIRE(paletteOrNull->InsertHighlighted() == true);
    CHECK(inspector->isVisible() == false);
    CHECK(offeredConfiguration == QStringLiteral("LightTransformer"));
    const QByteArray afterManifest = document.GetDraft(COMPUTE_MANIFEST);
    CHECK(afterManifest.contains("LightTransformerDecodeIrradiance") == true);
    CHECK(afterManifest.contains("\"light_transformer\": true") == true);
    CHECK(document.GetDraft(QStringLiteral("light_transformer/model.json")).isEmpty() == false);
    CHECK(document.GetDraft(QStringLiteral("light_transformer/main_shaders/query.lusl")).isEmpty() == false);
    workspace.Undo();
    CHECK(document.GetDraft(ROOT_GRAPH) == beforeRoot);
    CHECK(document.GetDraft(COMPUTE_MANIFEST) == beforeManifest);
    CHECK(document.GetFiles() == beforeFiles);
    workspace.Redo();
    CHECK(document.GetDraft(COMPUTE_MANIFEST) == afterManifest);
    CHECK(document.GetDraft(QStringLiteral("light_transformer/model.json")).isEmpty() == false);
    RequireValidation(workspace);
}

TEST_CASE("ReSTIR import shares a ray technique that permits visibility-buffer inputs",
          "[editor][render-graph][restir-library][template-instance]")
{
    QTemporaryDir project;
    RendererWorkspace workspace({});
    workspace.SetProject(project.path(), 1);
    tests::SetTemplateAuthoringProfiles(workspace.GetDocument());
    workspace.SetLivePreview(false);
    RenderGraphDocument& document = workspace.GetDocument();
    QString error;
    REQUIRE(document.ApplyConfigurationTemplate(ROOT_GRAPH,
                                                QStringLiteral("Reflections"),
                                                QStringLiteral("visibility-secondary-rays"),
                                                error) == RenderGraphDocumentStatus::Ok);
    constexpr int32 APPROVED_PROGRAMS = 64;
    RenderGraphTemplateBudgetIncrease budget;
    budget.ApprovedPrograms = APPROVED_PROGRAMS;
    const RenderGraphDocumentStatus status = document.ApplyConfigurationTemplate(ROOT_GRAPH,
                                                                                 QStringLiteral("Lighting"),
                                                                                 QStringLiteral("restir-di"),
                                                                                 error,
                                                                                 {},
                                                                                 &budget);
    INFO(error.toStdString());
    REQUIRE(status == RenderGraphDocumentStatus::Ok);
    const QJsonObject interface = FindRayTechnique(document.GetDraft(QStringLiteral("main.lushader.json")))
                                      .value(QStringLiteral("scene_interface"))
                                      .toObject();
    CHECK(interface.value(QStringLiteral("visibility_buffer")).toBool() == true);
    CHECK(document.GetDraft(QStringLiteral("Lighting.lurender.json")).contains("RestirGenerate") == true);
}
