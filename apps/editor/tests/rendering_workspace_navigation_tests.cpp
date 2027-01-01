// Rendering workspace RW2 and RW4 in the native shell: a clean project with the shipped visibility
// and secondary rays template, Graph, Code and World together with Properties hidden. RW2 opens
// Generate of the nested trace pass from the canvas, pins it, inspects another instance, returns
// with Back and reaches the same stage from Shader Explorer and the View menu. RW4 switches the six
// rendering layouts during that dirty, pinned edit and covers saved layouts, Focus Pane, floating
// documents, display loss, text composition, host sizes and per-project preferences.
#include "internal/code_document_tab.h"
#include "internal/code_editor.h"
#include "internal/code_editor_area.h"
#include "internal/controller.h"
#include "internal/document_well.h"
#include "internal/level_workspace.h"
#include "internal/main_window.h"
#include "internal/material_inspection.h"
#include "internal/render_graph_canvas.h"
#include "internal/render_graph_document.h"
#include "internal/render_graph_provider_library_window.h"
#include "internal/render_graph_resource_inspection.h"
#include "internal/render_graph_shader_explorer_window.h"
#include "internal/render_graph_shader_navigation.h"
#include "internal/render_graph_stage_bar.h"
#include "internal/render_preview.h"
#include "internal/renderer_workspace.h"
#include "internal/rendering_layouts.h"
#include "internal/world_document.h"
#include "internal/world_tag_changes.h"
#include "internal/world_workspace.h"
#include "scene_fixture.h"

#include <ludus/platform/entropy.h>

#include <ludus/foundation/base/types.h>

#include <catch2/catch_test_macros.hpp>

#include <QAbstractButton>
#include <QAction>
#include <QApplication>
#include <QByteArray>
#include <QDialog>
#include <QDir>
#include <QDockWidget>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QInputDialog>
#include <QInputMethodEvent>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QPointer>
#include <QPushButton>
#include <QScreen>
#include <QSignalSpy>
#include <QSplitter>
#include <QStatusBar>
#include <QString>
#include <QTabWidget>
#include <QTemporaryDir>
#include <QTest>
#include <QTextCursor>
#include <QTimer>
#include <QToolButton>
#include <QTreeWidget>

using namespace ludus::editor;
using namespace ludus::foundation;
namespace
{
constexpr int32 WINDOW_WIDTH = 1440;
constexpr int32 WINDOW_HEIGHT = 900;
constexpr QLatin1StringView LIBRARY{"library.lurender.json"};
constexpr QLatin1StringView GENERATE{"main_shaders/generate.lusl"};

QByteArray ReadBytes(const QString& path)
{
    QFile file(path);
    REQUIRE(file.open(QIODevice::ReadOnly) == true);
    return file.readAll();
}

void WriteBytes(const QString& path, const QByteArray& bytes)
{
    REQUIRE(QDir().mkpath(QFileInfo(path).absolutePath()) == true);
    QFile file(path);
    REQUIRE(file.open(QIODevice::WriteOnly | QIODevice::Truncate) == true);
    REQUIRE(file.write(bytes) == bytes.size());
}

/// A project with only its descriptor and the shipped visibility and secondary rays package as its
/// graphs/Main, with a second instance `transport2` of the transport library.
QString WriteProject(const QTemporaryDir& directory)
{
    const QString root = QFileInfo(directory.path()).canonicalFilePath();
    const QString descriptor = QDir(root).filePath(QStringLiteral("ludus.project.json"));
    WriteBytes(descriptor, QByteArrayLiteral(R"json({"version":1,"name":"demo","provider":"cmake",
"source_dir":".","preset":"linux-clang-debug","target":"app","run":{"cwd":".","args":[]}})json"));
    const QDir source(
        QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT "/modules/graphics/renderer/render_graphs/visibility_secondary_rays"));
    const QString package = QDir(root).filePath(QStringLiteral("graphs/Main"));
    for (const QString& file : {QString(LIBRARY),
                                QStringLiteral("main_shaders/closest.lusl"),
                                QStringLiteral("main_shaders/color.lusl"),
                                QStringLiteral("main_shaders/depth.lusl"),
                                QString(GENERATE),
                                QStringLiteral("main_shaders/geometry.lusl"),
                                QStringLiteral("main_shaders/miss.lusl")})
    {
        WriteBytes(QDir(package).filePath(file), ReadBytes(source.filePath(file)));
    }
    QByteArray manifest = ReadBytes(source.filePath(QStringLiteral("main.lushader.json.in")));
    manifest.replace("@LUDUS_DEFAULT_RENDER_GRAPH_PROFILES@", "[\"metal\"]");
    WriteBytes(QDir(package).filePath(QStringLiteral("main.lushader.json")), manifest);
    QJsonObject graph =
        QJsonDocument::fromJson(ReadBytes(source.filePath(QStringLiteral("main.lurender.json")))).object();
    QJsonArray configurations = graph.value(QStringLiteral("configurations")).toArray();
    QJsonObject configuration = configurations.at(0).toObject();
    QJsonArray nodes = configuration.value(QStringLiteral("nodes")).toArray();
    nodes.append(QJsonObject{{QStringLiteral("id"), QStringLiteral("transport2")},
                             {QStringLiteral("kind"), QStringLiteral("Subgraph")},
                             {QStringLiteral("asset"), LIBRARY},
                             {QStringLiteral("configuration"), QStringLiteral("VisibilitySecondaryRays")}});
    configuration.insert(QStringLiteral("nodes"), nodes);
    configurations.replace(0, configuration);
    graph.insert(QStringLiteral("configurations"), configurations);
    WriteBytes(QDir(package).filePath(QStringLiteral("main.lurender.json")), QJsonDocument(graph).toJson());
    return descriptor;
}

void Settle()
{
    QApplication::processEvents();
    QTest::qWait(20);
    QApplication::processEvents();
}

template <typename T>
T& Find(const QObject& parent, const QString& name)
{
    INFO("findChild(" << parent.objectName().toStdString() << ", " << name.toStdString() << ")");
    T* childOrNull = parent.findChild<T*>(name);
    REQUIRE(childOrNull != nullptr);
    return *childOrNull;
}

void Capture(QWidget& inoutWidget, const QString& name)
{
    const QString capture = qEnvironmentVariable("LUDUS_EDITOR_LAYOUT_CAPTURE");
    if (capture.isEmpty() == false)
    {
        REQUIRE(inoutWidget.grab().save(capture + QStringLiteral("-") + name + QStringLiteral(".png")) == true);
    }
}
} // namespace

TEST_CASE("Rendering Workspace opens, pins and returns to a nested shader stage in a clean project",
          "[editor][layout][shell][rendering-workspace][rw2]")
{
    QTemporaryDir project;
    QTemporaryDir settings;
    EditorController controller(ToolingPaths{}, nullptr, settings.filePath(QStringLiteral("recent.json")));
    MainWindow window(&controller, nullptr, settings.filePath(QStringLiteral("workspace.json")));
    window.resize(WINDOW_WIDTH, WINDOW_HEIGHT);
    window.show();
    window.activateWindow();
    controller.OpenProject(WriteProject(project));
    RendererWorkspace& renderer = Find<RendererWorkspace>(window, QString());
    WorldWorkspace& world = Find<WorldWorkspace>(window, QString());
    CodeEditorArea& code = Find<CodeEditorArea>(window, QString());
    renderer.SetLivePreview(false);
    REQUIRE(renderer.IsBuiltIn() == false);
    REQUIRE(world.Create(QFileInfo(project.path()).canonicalFilePath() + QStringLiteral("/workspace.world.json")) ==
            true);
    Settle();
    DocumentWell& well = Find<DocumentWell>(window, QString());
    REQUIRE(well.OpenDocument(&world) == true);
    Find<QAction>(window, QStringLiteral("view.renderingWorkspace")).trigger();
    Settle();
    CHECK(Find<QDockWidget>(window, QStringLiteral("propertiesDock")).isHidden() == true);
    RenderGraphCanvas& canvas = renderer.GetCanvas();
    REQUIRE(canvas.isVisible() == true);
    REQUIRE(code.isVisible() == true);

    // Enter the nested transport instance and open Generate of its trace pass from the canvas.
    REQUIRE(canvas.ActivateNode(QStringLiteral("transport")) == true);
    canvas.SelectNode(QStringLiteral("trace"));
    Q_EMIT canvas.NodesSelected({QStringLiteral("trace")});
    Settle();
    REQUIRE(canvas.GetStageBar().GetStages().size() == 3);
    REQUIRE(canvas.RequestShaderStage(QStringLiteral("trace"), QStringLiteral("ray_generation")) == true);
    Settle();
    CodeDocumentTab* pinnedOrNull = code.GetActiveTabOrNull();
    REQUIRE(pinnedOrNull != nullptr);
    CHECK(pinnedOrNull->GetPath() == GENERATE);
    RenderGraphShaderNavigationBar* barOrNull = renderer.GetShaderNavigationOrNull();
    REQUIRE(barOrNull != nullptr);
    CHECK(barOrNull->isVisible() == true);
    CHECK(barOrNull->GetLocationText().startsWith(QStringLiteral("transport / trace · Generate")) == true);
    Capture(window, QStringLiteral("rw2-stage"));

    // Pin a dirty shader, inspect the other instance and come back.
    QTextCursor edit(pinnedOrNull->GetEditor().document());
    edit.insertText(QStringLiteral("// pinned\n"));
    REQUIRE(renderer.GetDocument().IsFileDirty(GENERATE) == true);
    Find<QToolButton>(*barOrNull, QStringLiteral("renderGraphShaderPin")).click();
    REQUIRE(renderer.IsShaderPinned() == true);
    REQUIRE(canvas.GetHistory().VisitAncestor(0) == true);
    REQUIRE(canvas.ActivateNode(QStringLiteral("transport2")) == true);
    canvas.SelectNode(QStringLiteral("trace"));
    Q_EMIT canvas.NodesSelected({QStringLiteral("trace")});
    Settle();
    CHECK(code.GetActiveTabOrNull() == pinnedOrNull);
    Capture(window, QStringLiteral("rw2-pinned"));
    Q_EMIT canvas.ResourceInspectionRequested(QStringLiteral("trace.visibility"), false);
    RenderGraphResourceInspector& inspector = Find<RenderGraphResourceInspector>(renderer, QString());
    REQUIRE(inspector.isVisible() == true);
    CHECK(inspector.GetDetailsText().contains(QStringLiteral("Main/transport2/raster.color")) == true);
    CHECK(inspector.GetDetailsText().contains(QStringLiteral("Main/transport2/trace.visibility")) == true);
    CHECK(inspector.GetDetailsText().contains(QStringLiteral("Main/transport2/visibility")) == true);
    inspector.SetPinned(true);
    Q_EMIT canvas.ResourceHovered(QStringLiteral("raster.depth"), true);
    CHECK(inspector.GetDetailsText().contains(QStringLiteral("Main/transport2/visibility")) == true);
    CHECK(renderer.IsShaderPinned() == true);
    CHECK(code.GetActiveTabOrNull() == pinnedOrNull);
    Capture(window, QStringLiteral("rw6-upstream"));
    Capture(inspector, QStringLiteral("rw6-inspector"));
    inspector.close();
    Find<QToolButton>(*barOrNull, QStringLiteral("renderGraphShaderBack")).click();
    Settle();
    CHECK(canvas.GetHistory().GetPath().constLast().Instance == QStringLiteral("transport"));
    CHECK(code.GetActiveTabOrNull() == pinnedOrNull);
    CHECK(renderer.GetDocument().IsFileDirty(GENERATE) == true);

    // The same stage from Shader Explorer, reached through the View menu and the shader's own action.
    Find<QAction>(window, QStringLiteral("viewShaderExplorerToolWindow")).trigger();
    Settle();
    QDockWidget& explorerDock = Find<QDockWidget>(window, QStringLiteral("shaderExplorerDock"));
    CHECK(explorerDock.isVisible() == true);
    REQUIRE(renderer.ShowInShaderExplorer(GENERATE) == true);
    RenderGraphShaderExplorerWindow& explorer = Find<RenderGraphShaderExplorerWindow>(explorerDock, QString());
    REQUIRE(explorer.GetTree().currentItem() != nullptr);
    CHECK(explorer.GetTree().currentItem()->text(0) == GENERATE);
    Capture(window, QStringLiteral("rw2-explorer"));

    // The Algorithm Library opens from the same menu and names the pass selected on the canvas.
    Find<QAction>(window, QStringLiteral("viewAlgorithmLibraryToolWindow")).trigger();
    Settle();
    QDockWidget& libraryDock = Find<QDockWidget>(window, QStringLiteral("algorithmLibraryDock"));
    CHECK(libraryDock.isVisible() == true);
    RenderGraphProviderLibraryWindow& library = Find<RenderGraphProviderLibraryWindow>(libraryDock, QString());
    // This window has no render-graph tool, so the library says so instead of listing nothing. A draft change
    // while the library opens delays its first read, so wait for the message.
    const bool hasSetupMessage = QTest::qWaitFor(
        [&library]() { return library.GetStatus().contains(QStringLiteral("Repair project setup")) == true; });
    INFO("library status: " << library.GetStatus().toStdString());
    CHECK(hasSetupMessage == true);
    CHECK(library.BindCurrent() == false);
    Capture(window, QStringLiteral("rw3-algorithm-library"));
}

namespace
{
constexpr int32 NARROW_WINDOW_WIDTH = 1000;
constexpr int32 NARROW_WINDOW_HEIGHT = 700;
constexpr int32 WIDE_WINDOW_WIDTH = 1920;
constexpr int32 WIDE_WINDOW_HEIGHT = 1080;
/// Somewhere no test display reaches, like a monitor that was unplugged.
constexpr int32 OFFSCREEN_COORDINATE = 30000;
/// Splitter handles and minimum sizes move a restored ratio by a few pixels.
constexpr float64 RATIO_TOLERANCE = 0.02;
constexpr QLatin1StringView SAVED_LAYOUT{"Wide pipeline"};
constexpr int32 DIALOG_POLL_MILLISECONDS = 10;
constexpr int32 DIALOG_POLL_ATTEMPTS = 500;

/// Open the project of WriteProject in window with a new World current, as a first visit leaves it.
void OpenWithWorld(EditorController& inoutController,
                   MainWindow& inoutWindow,
                   const QTemporaryDir& project,
                   const QSize& size,
                   bool shouldWriteProject = true)
{
    inoutWindow.resize(size);
    inoutWindow.show();
    inoutWindow.activateWindow();
    const QString root = QFileInfo(project.path()).canonicalFilePath();
    inoutController.OpenProject(shouldWriteProject == true ? WriteProject(project)
                                                           : QDir(root).filePath(QStringLiteral("ludus.project.json")));
    RendererWorkspace& renderer = Find<RendererWorkspace>(inoutWindow, QString());
    renderer.SetLivePreview(false);
    REQUIRE(renderer.IsBuiltIn() == false);
    WorldWorkspace& world = Find<WorldWorkspace>(inoutWindow, QString());
    const QString worldFile = root + QStringLiteral("/workspace.world.json");
    REQUIRE((QFileInfo::exists(worldFile) == true ? world.Open(worldFile) : world.Create(worldFile)) == true);
    // Saved, so closing the window asks nothing.
    REQUIRE(world.Save() == true);
    Settle();
    REQUIRE(Find<DocumentWell>(inoutWindow, QString()).OpenDocument(&world) == true);
}

/// Give window keyboard focus back after a dialog or floating window took it.
void ActivateWindow(MainWindow& inoutWindow)
{
    inoutWindow.raise();
    inoutWindow.activateWindow();
    REQUIRE(QTest::qWaitForWindowActive(&inoutWindow) == true);
}

QAction& LayoutAction(const MainWindow& window, RenderingPreset preset)
{
    return Find<QAction>(window, QStringLiteral("view.renderingLayout.") + QString(GetRenderingPresetInfo(preset).Id));
}

void ChooseLayout(MainWindow& inoutWindow, RenderingPreset preset)
{
    LayoutAction(inoutWindow, preset).trigger();
    Settle();
}

void TriggerAction(MainWindow& inoutWindow, const QString& name)
{
    Find<QAction>(inoutWindow, name).trigger();
    Settle();
}

QString GetStatus(const MainWindow& window)
{
    return window.statusBar()->currentMessage();
}

float64 GetFirstRatio(const QJsonObject& state)
{
    return state.value(QStringLiteral("split")).toObject().value(QStringLiteral("ratios")).toArray().at(0).toDouble();
}

/// The document arrangement without the active group, which focus changes move.
QJsonObject GetArrangement(const DocumentWell& well)
{
    QJsonObject state = well.SaveState();
    state.remove(QStringLiteral("active"));
    return state;
}

QStringList DescribePath(const QVector<RenderGraphHistoryLocation>& path)
{
    QStringList locations;
    for (const RenderGraphHistoryLocation& location : path)
    {
        locations.append(location.File + QLatin1Char('|') + location.Configuration + QLatin1Char('|') +
                         location.Instance);
    }
    return locations;
}

/// Refresh the Rendering Layout menu, as opening it does, and return its saved-layout entries.
QList<QAction*> GetSavedLayoutActions(const MainWindow& window)
{
    QMenu& menu = Find<QMenu>(window, QStringLiteral("renderingLayoutMenu"));
    Q_EMIT menu.aboutToShow();
    QList<QAction*> saved;
    for (QAction* action : menu.actions())
    {
        if (action->objectName() == QStringLiteral("view.savedRenderingLayout"))
        {
            saved.append(action);
        }
    }
    return saved;
}

/// Open Generate of transport/trace from the canvas, edit it without saving and pin it.
CodeDocumentTab& EditAndPinGenerate(RendererWorkspace& inoutRenderer, CodeEditorArea& inoutCode)
{
    RenderGraphCanvas& canvas = inoutRenderer.GetCanvas();
    REQUIRE(canvas.ActivateNode(QStringLiteral("transport")) == true);
    canvas.SelectNode(QStringLiteral("trace"));
    Q_EMIT canvas.NodesSelected({QStringLiteral("trace")});
    Settle();
    REQUIRE(canvas.RequestShaderStage(QStringLiteral("trace"), QStringLiteral("ray_generation")) == true);
    Settle();
    CodeDocumentTab* tabOrNull = inoutCode.GetActiveTabOrNull();
    REQUIRE(tabOrNull != nullptr);
    REQUIRE(tabOrNull->GetPath() == GENERATE);
    QTextCursor edit(tabOrNull->GetEditor().document());
    edit.insertText(QStringLiteral("// layout journey\n"));
    REQUIRE(inoutRenderer.GetDocument().IsFileDirty(GENERATE) == true);
    RenderGraphShaderNavigationBar* barOrNull = inoutRenderer.GetShaderNavigationOrNull();
    REQUIRE(barOrNull != nullptr);
    Find<QToolButton>(*barOrNull, QStringLiteral("renderGraphShaderPin")).click();
    REQUIRE(inoutRenderer.IsShaderPinned() == true);
    return *tabOrNull;
}

bool IsNear(float64 value, float64 expected)
{
    const float64 difference = value > expected ? value - expected : expected - value;
    return difference < RATIO_TOLERANCE;
}

/// Answer the modal dialogs that open next, in order: a QInputDialog with the answer's text, a
/// QMessageBox by clicking the button labelled with it. inoutAnswered counts the answers given.
void ScheduleAnswers(const QStringList& answers,
                     int32& inoutAnswered,
                     int32 attempts,
                     const QPointer<QWidget>& previous)
{
    QTimer::singleShot(DIALOG_POLL_MILLISECONDS, [answers, &inoutAnswered, attempts, previous]() {
        QWidget* modalOrNull = QApplication::activeModalWidget();
        if (modalOrNull == nullptr || modalOrNull == previous.data())
        {
            if (attempts > 0)
            {
                ScheduleAnswers(answers, inoutAnswered, attempts - 1, previous);
            }
            return;
        }
        const QString& text = answers.at(inoutAnswered);
        const QPointer<QWidget> answered(modalOrNull);
        ++inoutAnswered;
        if (inoutAnswered < answers.size())
        {
            ScheduleAnswers(answers, inoutAnswered, DIALOG_POLL_ATTEMPTS, answered);
        }
        if (QInputDialog* inputOrNull = qobject_cast<QInputDialog*>(modalOrNull); inputOrNull != nullptr)
        {
            inputOrNull->setTextValue(text);
            inputOrNull->accept();
            return;
        }
        QMessageBox* boxOrNull = qobject_cast<QMessageBox*>(modalOrNull);
        if (boxOrNull == nullptr)
        {
            modalOrNull->close();
            return;
        }
        for (QAbstractButton* button : boxOrNull->buttons())
        {
            if (button->text() == text)
            {
                button->click();
                return;
            }
        }
        boxOrNull->reject();
    });
}

void AnswerDialogs(const QStringList& answers, int32& outAnswered)
{
    outAnswered = 0;
    ScheduleAnswers(answers, outAnswered, DIALOG_POLL_ATTEMPTS, QPointer<QWidget>());
}
} // namespace

TEST_CASE("Rendering layouts switch during a dirty pinned edit without saving, building or moving the camera",
          "[editor][layout][shell][rendering-workspace][rw4]")
{
    QTemporaryDir project;
    QTemporaryDir settings;
    EditorController controller(ToolingPaths{}, nullptr, settings.filePath(QStringLiteral("recent.json")));
    MainWindow window(&controller, nullptr, settings.filePath(QStringLiteral("workspace.json")));
    OpenWithWorld(controller, window, project, QSize(WINDOW_WIDTH, WINDOW_HEIGHT));
    RendererWorkspace& renderer = Find<RendererWorkspace>(window, QString());
    WorldWorkspace& world = Find<WorldWorkspace>(window, QString());
    CodeEditorArea& code = Find<CodeEditorArea>(window, QString());
    DocumentWell& well = Find<DocumentWell>(window, QString());
    QWidget* worldHost = world.parentWidget();
    REQUIRE(worldHost != nullptr);

    // First entry suggests a layout from the work at hand and says how to choose another.
    TriggerAction(window, QStringLiteral("view.renderingWorkspace"));
    const QString pipeline = QString(GetRenderingPresetInfo(RenderingPreset::PipelineDevelopment).Title);
    CHECK(GetStatus(window).startsWith(pipeline + QStringLiteral(" suggested")) == true);
    CHECK(LayoutAction(window, RenderingPreset::PipelineDevelopment).isChecked() == true);
    REQUIRE(well.GetGroupCount() == 3);
    CHECK(well.GetGroupDepth(&renderer) == 2);
    CHECK(well.GetGroupDepth(&code) == 2);
    CHECK(well.GetGroupOrientation(&code) == Qt::Vertical);
    CHECK(well.GetGroupDepth(&world) == 1);
    CHECK(world.parentWidget() == worldHost);
    CHECK(Find<QDockWidget>(window, QStringLiteral("propertiesDock")).isHidden() == true);
    const QJsonObject original = GetArrangement(well);
    Capture(window, QStringLiteral("rw4-pipeline"));

    CodeDocumentTab& pinned = EditAndPinGenerate(renderer, code);
    RenderGraphCanvas& canvas = renderer.GetCanvas();
    // Navigation never switches the layout.
    REQUIRE(canvas.GetHistory().VisitAncestor(0) == true);
    REQUIRE(canvas.ActivateNode(QStringLiteral("transport2")) == true);
    Find<QToolButton>(*renderer.GetShaderNavigationOrNull(), QStringLiteral("renderGraphShaderBack")).click();
    Settle();
    CHECK(GetArrangement(well) == original);
    CHECK(LayoutAction(window, RenderingPreset::PipelineDevelopment).isChecked() == true);

    RenderGraphDocument& document = renderer.GetDocument();
    const QString root = QFileInfo(project.path()).canonicalFilePath();
    const QString generateFile = QDir(root).filePath(QStringLiteral("graphs/Main/") + QString(GENERATE));
    const QByteArray disk = ReadBytes(generateFile);
    const QByteArray draft = document.GetDraft(GENERATE);
    const uint64 revision = document.GetRevision();
    const bool canUndo = document.CanUndo();
    const QString graph = document.GetRootGraph();
    const QStringList path = DescribePath(canvas.GetHistory().GetPath());
    const uint64 camera = world.GetRenderPreview().GetCameraRevision();
    QSignalSpy jobs(&renderer, &RendererWorkspace::JobFinished);
    const auto checkWorkKept = [&]() {
        CHECK(document.IsFileDirty(GENERATE) == true);
        CHECK(document.GetDraft(GENERATE) == draft);
        CHECK(document.GetRevision() == revision);
        CHECK(document.CanUndo() == canUndo);
        CHECK(document.GetRootGraph() == graph);
        CHECK(DescribePath(canvas.GetHistory().GetPath()) == path);
        CHECK(renderer.IsShaderPinned() == true);
        CHECK(renderer.GetShaderPin().File == GENERATE);
        CHECK(code.GetActiveTabOrNull() == &pinned);
        CHECK(world.GetRenderPreview().GetCameraRevision() == camera);
        CHECK(world.parentWidget() == worldHost);
        CHECK(renderer.IsJobActive() == false);
        CHECK(jobs.isEmpty() == true);
        CHECK(ReadBytes(generateFile) == disk);
    };

    for (const RenderingPreset preset : GetRenderingPresets())
    {
        INFO(QString(GetRenderingPresetInfo(preset).Id).toStdString());
        ChooseLayout(window, preset);
        CHECK(LayoutAction(window, preset).isChecked() == true);
        CHECK(well.IsDocumentCurrent(&world) == true);
        // A layout that leaves a view out keeps it as a background tab; nothing is closed.
        CHECK(well.IsDocumentOpen(&renderer) == true);
        CHECK(well.IsDocumentOpen(&code) == true);
        checkWorkKept();
        switch (preset)
        {
            case RenderingPreset::MaterialAuthoring:
                CHECK(well.GetGroupCount() == 1);
                CHECK(Find<QDockWidget>(window, QStringLiteral("propertiesDock")).isHidden() == false);
                break;
            case RenderingPreset::ShaderDevelopment:
                CHECK(well.GetGroupCount() == 2);
                CHECK(well.IsDocumentCurrent(&code) == true);
                break;
            case RenderingPreset::PipelineDevelopment:
                CHECK(GetArrangement(well) == original);
                break;
            case RenderingPreset::GraphComposition:
                CHECK(well.GetGroupCount() == 2);
                CHECK(well.IsDocumentCurrent(&renderer) == true);
                CHECK(well.IsDocumentCurrent(&code) == false);
                break;
            case RenderingPreset::GraphicsDebugging:
                CHECK(well.IsDocumentCurrent(&renderer) == true);
                CHECK(Find<QDockWidget>(window, QStringLiteral("renderPreviewDock")).isHidden() == false);
                break;
            case RenderingPreset::PerformanceAnalysis:
                CHECK(well.IsDocumentCurrent(&renderer) == true);
                CHECK(Find<QDockWidget>(window, QStringLiteral("profilingDock")).isHidden() == false);
                break;
        }
    }

    // The chosen layout remembers the user's splits; Restore Preset and Previous Layout move between them.
    ChooseLayout(window, RenderingPreset::PipelineDevelopment);
    QSplitter& splitter = Find<QSplitter>(well, QStringLiteral("documentGroupSplitter"));
    const QList<int32> sizes = splitter.sizes();
    REQUIRE(sizes.size() == 2);
    const int32 total = sizes.at(0) + sizes.at(1);
    splitter.setSizes({total - total / 4, total / 4});
    Settle();
    const float64 adjusted = GetFirstRatio(well.SaveState());
    REQUIRE(adjusted > GetFirstRatio(original) + RATIO_TOLERANCE);
    ChooseLayout(window, RenderingPreset::GraphComposition);
    ChooseLayout(window, RenderingPreset::PipelineDevelopment);
    CHECK(IsNear(GetFirstRatio(well.SaveState()), adjusted) == true);
    // Entering the Rendering Workspace again only focuses the working view.
    TriggerAction(window, QStringLiteral("view.renderingWorkspace"));
    CHECK(IsNear(GetFirstRatio(well.SaveState()), adjusted) == true);
    TriggerAction(window, QStringLiteral("view.restoreRenderingPreset"));
    CHECK(IsNear(GetFirstRatio(well.SaveState()), GetFirstRatio(original)) == true);
    TriggerAction(window, QStringLiteral("view.previousRenderingLayout"));
    CHECK(IsNear(GetFirstRatio(well.SaveState()), adjusted) == true);
    checkWorkKept();

    // Save Layout As keeps the arrangement for every project; choosing it brings the splits back.
    int32 answered = 0;
    AnswerDialogs({QString(SAVED_LAYOUT)}, answered);
    TriggerAction(window, QStringLiteral("view.saveRenderingLayout"));
    CHECK(answered == 1);
    CHECK(GetStatus(window).contains(QString(SAVED_LAYOUT)) == true);
    const QString library = settings.filePath(QStringLiteral("rendering-layouts.json"));
    REQUIRE(QFileInfo::exists(library) == true);
    QList<QAction*> saved = GetSavedLayoutActions(window);
    REQUIRE(saved.size() == 1);
    CHECK(saved.first()->text() == QString(SAVED_LAYOUT));
    ChooseLayout(window, RenderingPreset::ShaderDevelopment);
    // Choosing a layout rebuilds the menu's saved entries.
    GetSavedLayoutActions(window).first()->trigger();
    Settle();
    CHECK(well.GetGroupCount() == 3);
    CHECK(IsNear(GetFirstRatio(well.SaveState()), adjusted) == true);
    CHECK(GetSavedLayoutActions(window).first()->isChecked() == true);
    checkWorkKept();
    // Saving again under the same name asks before replacing; deleting asks too, with Cancel the default.
    AnswerDialogs({QString(SAVED_LAYOUT), QStringLiteral("&Replace")}, answered);
    TriggerAction(window, QStringLiteral("view.saveRenderingLayout"));
    CHECK(answered == 2);
    CHECK(GetSavedLayoutActions(window).size() == 1);
    QMenu& remove = Find<QMenu>(window, QStringLiteral("renderingDeleteLayoutMenu"));
    REQUIRE(remove.actions().size() == 1);
    AnswerDialogs({QStringLiteral("Cancel")}, answered);
    remove.actions().first()->trigger();
    Settle();
    CHECK(GetSavedLayoutActions(window).size() == 1);
    AnswerDialogs({QStringLiteral("&Delete")}, answered);
    remove.actions().first()->trigger();
    Settle();
    CHECK(answered == 1);
    CHECK(GetSavedLayoutActions(window).isEmpty() == true);
    CHECK(GetArrangement(well).value(QStringLiteral("groups")).toArray().size() == 3);

    // Focus Pane enlarges the active pane and gives the split back, from the menu and the keyboard.
    ActivateWindow(window);
    REQUIRE(well.OpenDocument(&code) == true);
    pinned.GetEditor().setFocus();
    Settle();
    const QJsonObject beforeFocus = GetArrangement(well);
    TriggerAction(window, QStringLiteral("view.focusPane"));
    CHECK(well.IsPaneFocused() == true);
    CHECK(world.isVisible() == false);
    CHECK(Find<QAction>(window, QStringLiteral("view.focusPane")).isChecked() == true);
    TriggerAction(window, QStringLiteral("view.focusPane"));
    CHECK(well.IsPaneFocused() == false);
    CHECK(world.isVisible() == true);
    CHECK(GetArrangement(well) == beforeFocus);
    QTest::keyClick(&pinned.GetEditor(), Qt::Key_Return, Qt::ControlModifier | Qt::AltModifier);
    Settle();
    CHECK(well.IsPaneFocused() == true);
    QTest::keyClick(&pinned.GetEditor(), Qt::Key_Return, Qt::ControlModifier | Qt::AltModifier);
    Settle();
    CHECK(well.IsPaneFocused() == false);
    CHECK(pinned.GetEditor().hasFocus() == true);
    checkWorkKept();
    Capture(window, QStringLiteral("rw4-saved"));
}

TEST_CASE("Rendering layouts float documents, survive a lost display and wait for text composition",
          "[editor][layout][shell][rendering-workspace][rw4]")
{
    QTemporaryDir project;
    QTemporaryDir settings;
    EditorController controller(ToolingPaths{}, nullptr, settings.filePath(QStringLiteral("recent.json")));
    MainWindow window(&controller, nullptr, settings.filePath(QStringLiteral("workspace.json")));
    OpenWithWorld(controller, window, project, QSize(WIDE_WINDOW_WIDTH, WIDE_WINDOW_HEIGHT));
    RendererWorkspace& renderer = Find<RendererWorkspace>(window, QString());
    WorldWorkspace& world = Find<WorldWorkspace>(window, QString());
    CodeEditorArea& code = Find<CodeEditorArea>(window, QString());
    DocumentWell& well = Find<DocumentWell>(window, QString());
    QDockWidget& explorer = Find<QDockWidget>(window, QStringLiteral("projectExplorerDock"));
    const bool isExplorerShown = explorer.isHidden() == false;
    TriggerAction(window, QStringLiteral("view.renderingWorkspace"));
    REQUIRE(well.GetGroupCount() == 3);
    CHECK(well.GetGroupDepth(&code) == 2);
    CHECK((explorer.isHidden() == false) == isExplorerShown);
    CodeDocumentTab& pinned = EditAndPinGenerate(renderer, code);

    // The live World stays docked; Code floats with the shell's shortcuts.
    REQUIRE(well.OpenDocument(&world) == true);
    Settle();
    QAction& floatAction = Find<QAction>(window, QStringLiteral("window.floatDocument"));
    CHECK(floatAction.isEnabled() == false);
    CHECK(floatAction.toolTip().contains(QStringLiteral("live World")) == true);
    REQUIRE(well.OpenDocument(&code) == true);
    Settle();
    REQUIRE(floatAction.isEnabled() == true);
    floatAction.trigger();
    Settle();
    REQUIRE(well.IsDocumentFloating(&code) == true);
    QWidget* floatingOrNull = well.GetFloatingWindowOrNull(&code);
    REQUIRE(floatingOrNull != nullptr);
    CHECK(floatingOrNull->actions().contains(&Find<QAction>(window, QStringLiteral("document.save"))) == true);
    CHECK(code.GetActiveTabOrNull() == &pinned);
    CHECK(well.IsDocumentCurrent(&world) == true);
    Capture(window, QStringLiteral("rw4-floating"));

    // A display that goes away takes no window with it.
    QDockWidget& properties = Find<QDockWidget>(window, QStringLiteral("propertiesDock"));
    properties.setFloating(true);
    properties.show();
    Settle();
    floatingOrNull->move(OFFSCREEN_COORDINATE, OFFSCREEN_COORDINATE);
    properties.move(OFFSCREEN_COORDINATE, OFFSCREEN_COORDINATE);
    Settle();
    Q_EMIT qApp->screenRemoved(QGuiApplication::primaryScreen());
    Settle();
    const QRect screen = QGuiApplication::primaryScreen()->availableGeometry();
    CHECK(screen.intersects(floatingOrNull->frameGeometry()) == true);
    CHECK(screen.intersects(properties.frameGeometry()) == true);
    CHECK(GetStatus(window).contains(QStringLiteral("disconnected display")) == true);

    // A layout leaves a detached tool where the user put it and docks floating documents it arranges.
    ChooseLayout(window, RenderingPreset::GraphComposition);
    CHECK(properties.isFloating() == true);
    CHECK(properties.isVisible() == true);
    CHECK(well.IsDocumentFloating(&code) == false);
    CHECK(well.IsDocumentOpen(&code) == true);
    ChooseLayout(window, RenderingPreset::MaterialAuthoring);
    CHECK(properties.isFloating() == true);
    properties.setFloating(false);

    // A layout change waits while the host composes text in an editor, then follows the commit.
    ChooseLayout(window, RenderingPreset::ShaderDevelopment);
    REQUIRE(well.IsDocumentCurrent(&code) == true);
    CodeEditor& editor = pinned.GetEditor();
    ActivateWindow(window);
    editor.setFocus();
    editor.moveCursor(QTextCursor::End);
    Settle();
    REQUIRE(editor.hasFocus() == true);
    QInputMethodEvent preedit(QStringLiteral("ka"), {});
    QApplication::sendEvent(&editor, &preedit);
    ChooseLayout(window, RenderingPreset::GraphComposition);
    CHECK(GetStatus(window).contains(QStringLiteral("text composition")) == true);
    CHECK(well.IsDocumentCurrent(&code) == true);
    CHECK(LayoutAction(window, RenderingPreset::GraphComposition).isChecked() == false);
    QInputMethodEvent commit;
    commit.setCommitString(QStringLiteral("\u304b"));
    QApplication::sendEvent(&editor, &commit);
    Settle();
    CHECK(editor.toPlainText().contains(QStringLiteral("\u304b")) == true);
    CHECK(LayoutAction(window, RenderingPreset::GraphComposition).isChecked() == true);
    CHECK(well.IsDocumentCurrent(&renderer) == true);
    CHECK(code.GetActiveTabOrNull() == &pinned);

    // A narrow host keeps the three surfaces and gives way with its optional tool windows.
    window.resize(NARROW_WINDOW_WIDTH, NARROW_WINDOW_HEIGHT);
    Settle();
    ChooseLayout(window, RenderingPreset::PipelineDevelopment);
    TriggerAction(window, QStringLiteral("view.restoreRenderingPreset"));
    CHECK(well.GetGroupCount() == 3);
    CHECK(well.IsDocumentCurrent(&world) == true);
    CHECK(explorer.isHidden() == true);
    CHECK(renderer.GetDocument().IsFileDirty(GENERATE) == true);
    CHECK(renderer.IsShaderPinned() == true);
    Capture(window, QStringLiteral("rw4-narrow"));
}

TEST_CASE("Rendering layouts are remembered per project and recover from corrupt preferences",
          "[editor][layout][shell][rendering-workspace][rw4]")
{
    QTemporaryDir first;
    QTemporaryDir second;
    QTemporaryDir settings;
    const QString preferences = settings.filePath(QStringLiteral("workspace.json"));
    const QString recent = settings.filePath(QStringLiteral("recent.json"));
    const QSize size(WINDOW_WIDTH, WINDOW_HEIGHT);
    {
        EditorController controller(ToolingPaths{}, nullptr, recent);
        MainWindow window(&controller, nullptr, preferences);
        OpenWithWorld(controller, window, first, size);
        TriggerAction(window, QStringLiteral("view.renderingWorkspace"));
        ChooseLayout(window, RenderingPreset::GraphComposition);
        REQUIRE(window.close() == true);
    }
    {
        // The project remembers its layout: entering the Rendering Workspace shows it again, without a suggestion.
        EditorController controller(ToolingPaths{}, nullptr, recent);
        MainWindow window(&controller, nullptr, preferences);
        OpenWithWorld(controller, window, first, size, false);
        CHECK(LayoutAction(window, RenderingPreset::GraphComposition).isChecked() == true);
        TriggerAction(window, QStringLiteral("view.renderingWorkspace"));
        DocumentWell& well = Find<DocumentWell>(window, QString());
        CHECK(LayoutAction(window, RenderingPreset::GraphComposition).isChecked() == true);
        CHECK(GetStatus(window).contains(QStringLiteral("suggested")) == false);
        CHECK(well.IsDocumentCurrent(&Find<RendererWorkspace>(window, QString())) == true);
        CHECK(well.IsDocumentCurrent(&Find<WorldWorkspace>(window, QString())) == true);
        REQUIRE(window.close() == true);
    }
    {
        // Another project keeps its own choice.
        EditorController controller(ToolingPaths{}, nullptr, recent);
        MainWindow window(&controller, nullptr, preferences);
        OpenWithWorld(controller, window, second, size);
        CHECK(LayoutAction(window, RenderingPreset::GraphComposition).isChecked() == false);
        TriggerAction(window, QStringLiteral("view.renderingWorkspace"));
        CHECK(GetStatus(window).contains(QStringLiteral("suggested")) == true);
        CHECK(LayoutAction(window, RenderingPreset::PipelineDevelopment).isChecked() == true);
        REQUIRE(window.close() == true);
    }
    // Corrupt preferences are reported and fall back to the presets; the unreadable file is left alone.
    const QByteArray broken = QByteArrayLiteral("{\"version\":1,\"layouts\":[");
    WriteBytes(settings.filePath(QStringLiteral("rendering-layouts.json")), broken);
    const QDir projects(settings.filePath(QStringLiteral("projects")));
    const QStringList files = projects.entryList({QStringLiteral("*.json")}, QDir::Files);
    REQUIRE(files.size() == 2);
    for (const QString& file : files)
    {
        QJsonObject layout = QJsonDocument::fromJson(ReadBytes(projects.filePath(file))).object();
        REQUIRE(layout.contains(QStringLiteral("rendering")) == true);
        layout.insert(QStringLiteral("rendering"),
                      QJsonObject{{QStringLiteral("version"), 1}, {QStringLiteral("choice"), QStringLiteral("x")}});
        WriteBytes(projects.filePath(file), QJsonDocument(layout).toJson(QJsonDocument::Compact));
    }
    {
        EditorController controller(ToolingPaths{}, nullptr, recent);
        MainWindow window(&controller, nullptr, preferences);
        OpenWithWorld(controller, window, first, size, false);
        CHECK(GetSavedLayoutActions(window).isEmpty() == true);
        for (const RenderingPreset preset : GetRenderingPresets())
        {
            CHECK(LayoutAction(window, preset).isChecked() == false);
        }
        TriggerAction(window, QStringLiteral("view.renderingWorkspace"));
        CHECK(LayoutAction(window, RenderingPreset::PipelineDevelopment).isChecked() == true);
        CHECK(Find<DocumentWell>(window, QString()).GetGroupCount() == 3);
        CHECK(ReadBytes(settings.filePath(QStringLiteral("rendering-layouts.json"))) == broken);
        REQUIRE(window.close() == true);
    }
}

TEST_CASE("RW5 Material Authoring edits coated-diffuse slots with Graph, Code and Properties hidden",
          "[editor][layout][shell][rendering-workspace][rw5]")
{
    QTemporaryDir project;
    QTemporaryDir settings;
    const QString root = QFileInfo(project.path()).canonicalFilePath();
    const QDir rootDir(root);
    const QString external = rootDir.filePath(QStringLiteral("external"));
    REQUIRE(QDir().mkpath(external) == true);
    WriteBytes(QDir(external).filePath(QStringLiteral("varnish_shell.pbrt")),
               QByteArrayLiteral(R"(LookAt 0 0 3 0 0 0 0 1 0
Camera "perspective" "float fov" 45
WorldBegin
LightSource "distant" "point3 from" [0 0 1] "point3 to" [0 0 0] "float illuminance" 2
LightSource "infinite" "rgb L" [0.2 0.2 0.2]
MakeNamedMaterial "Varnish" "string type" "coateddiffuse" "rgb reflectance" [0.5 0.3 0.1]
    "float roughness" 0.1 "bool remaproughness" false
NamedMaterial "Varnish"
Shape "trianglemesh" "point3 P" [0 0 0 1 0 0 0 1 0] "integer indices" [0 1 2]
)"));
    QString error;
    const QString relativeLevel = QStringLiteral("scenes/varnish_shell.lulevel");
    REQUIRE(ludus::editor::tests::PrepareImportedLevel(root, relativeLevel, external, error, "varnish_shell.pbrt") ==
            true);
    const QJsonObject level = QJsonDocument::fromJson(ReadBytes(rootDir.filePath(relativeLevel))).object();

    EditorController controller(ToolingPaths{}, nullptr, settings.filePath(QStringLiteral("recent.json")));
    MainWindow window(&controller, nullptr, settings.filePath(QStringLiteral("workspace.json")));
    OpenWithWorld(controller, window, project, QSize(WINDOW_WIDTH, WINDOW_HEIGHT));
    WorldWorkspace& world = Find<WorldWorkspace>(window, QString());
    RendererWorkspace& renderer = Find<RendererWorkspace>(window, QString());
    CodeEditorArea& code = Find<CodeEditorArea>(window, QString());
    DocumentWell& well = Find<DocumentWell>(window, QString());

    WorldDocument document = world.Document();
    REQUIRE(document.ImportScene(level, error) == true);
    const QString slotA =
        level.value(QStringLiteral("objects")).toArray().first().toObject().value(QStringLiteral("id")).toString();
    QString slotB;
    REQUIRE(document.DuplicateEntity(ludus::platform::GetSystemEntropySource(), error, slotA, slotB) == true);
    const QString worldPath = rootDir.filePath(QStringLiteral("worlds/material_rw5.luworld"));
    WriteBytes(worldPath, document.Encode());
    REQUIRE(world.Open(worldPath) == true);
    LevelWorkspace& scene = Find<LevelWorkspace>(world, QString());
    const auto waitForValidated = [&world, &scene, &slotA]() {
        constexpr int32 MAX_WAIT_MILLISECONDS = 15000;
        const bool isReady = QTest::qWaitFor(
            [&world, &scene, &slotA]() {
                return world.CanSave() == true && scene.CanStartOperation() == true &&
                       scene.GetPlacementValidation() == PlacementValidation::Ready &&
                       scene.GetPresentedScene().Definition != nullptr &&
                       GetSceneObjectMaterialOrNull(scene.GetPresentedScene(), slotA) != nullptr;
            },
            MAX_WAIT_MILLISECONDS);
        INFO("canSave=" << world.CanSave() << " canStart=" << scene.CanStartOperation()
                        << " validation=" << static_cast<int>(scene.GetPlacementValidation())
                        << " hasDefinition=" << (scene.GetPresentedScene().Definition != nullptr)
                        << " objects=" << scene.GetPresentedScene().Objects.size() << " slotA=" << slotA.toStdString()
                        << " status=" << scene.StatusText().toStdString());
        REQUIRE(isReady == true);
    };
    waitForValidated();
    REQUIRE(world.SelectEntity(slotA) == true);

    // Choose Material Authoring layout: Graph and Code stay hidden behind World.
    ChooseLayout(window, RenderingPreset::MaterialAuthoring);
    CHECK(well.IsDocumentCurrent(&world) == true);
    CHECK(well.IsDocumentCurrent(&renderer) == false);
    CHECK(well.IsDocumentCurrent(&code) == false);
    CHECK(renderer.isVisible() == false);
    CHECK(code.isVisible() == false);
    QDockWidget& propertiesDock = Find<QDockWidget>(window, QStringLiteral("propertiesDock"));
    propertiesDock.hide();
    Settle();

    QSignalSpy jobs(&renderer, &RendererWorkspace::JobFinished);
    // Open Material document from the World Materials list with Properties, Graph and Code all hidden.
    QDockWidget& worldListsDock = Find<QDockWidget>(window, QStringLiteral("worldListsDock"));
    CHECK(worldListsDock.isVisible() == true);
    QTabWidget& worldLists = Find<QTabWidget>(window, QStringLiteral("worldSidebarLists"));
    int32 materialsTabIndex = -1;
    for (int32 index = 0; index < worldLists.count(); ++index)
    {
        if (worldLists.tabText(index) == QStringLiteral("Materials"))
        {
            materialsTabIndex = index;
            break;
        }
    }
    REQUIRE(materialsTabIndex >= 0);
    worldLists.setCurrentIndex(materialsTabIndex);
    Settle();
    QTreeWidget& list = Find<QTreeWidget>(window, QStringLiteral("worldMaterials"));
    REQUIRE(list.topLevelItemCount() >= 1);
    QTreeWidgetItem* resource = list.topLevelItem(0);
    resource->setExpanded(true);
    REQUIRE(resource->childCount() == 2);
    for (int32 index = 0; index < resource->childCount(); ++index)
    {
        if (resource->child(index)->data(0, Qt::UserRole).toString() == slotA)
        {
            list.setCurrentItem(resource->child(index));
            break;
        }
    }
    QPushButton& editListed = Find<QPushButton>(window, QStringLiteral("worldEditListedMaterial"));
    REQUIRE(editListed.isEnabled() == true);
    editListed.click();
    INFO("materialsStatus: " << Find<QLabel>(window, QStringLiteral("worldMaterialsStatus")).text().toStdString());
    QDialog& dialog = Find<QDialog>(world, QStringLiteral("worldMaterialDocument"));
    REQUIRE(dialog.isVisible() == true);
    CHECK(Find<QLabel>(dialog, QStringLiteral("materialUsesSummary"))
              .text()
              .contains(QStringLiteral("2 slots use this material · 2 inherit · 0 overrides")) == true);
    CHECK(
        Find<QLabel>(dialog, QStringLiteral("materialInherited:alpha")).text().contains(QStringLiteral("Inherited:")) ==
        true);
    CHECK(Find<QLabel>(dialog, QStringLiteral("materialPreviewMeta"))
              .text()
              .contains(QStringLiteral("World camera and authored lights are preserved.")) == true);

    // Apply a slot-only override and confirm no graph/shader build ran and both panes stayed hidden.
    QLineEdit& alphaInput = Find<QLineEdit>(dialog, QStringLiteral("materialCoating:alpha"));
    alphaInput.setText(QStringLiteral("0.25"));
    Q_EMIT alphaInput.textEdited(alphaInput.text());
    Find<QPushButton>(dialog, QStringLiteral("materialApply")).click();
    waitForValidated();
    CHECK(jobs.isEmpty() == true);
    CHECK(renderer.isVisible() == false);
    CHECK(code.isVisible() == false);
    CHECK(Find<QLabel>(dialog, QStringLiteral("materialUsesSummary"))
              .text()
              .contains(QStringLiteral("1 inherits · 1 override")) == true);

    Find<QPushButton>(dialog, QStringLiteral("materialUndo")).click();
    waitForValidated();
    CHECK(Find<QLabel>(dialog, QStringLiteral("materialUsesSummary"))
              .text()
              .contains(QStringLiteral("2 inherit · 0 overrides")) == true);
    REQUIRE(world.Save() == true);
    constexpr int32 SAVE_WAIT_MILLISECONDS = 15000;
    REQUIRE(QTest::qWaitFor([&world]() { return world.CanSave() == true && world.Dirty() == false; },
                            SAVE_WAIT_MILLISECONDS) == true);

    // A project tag change reloads the World, so it waits for fields that are not applied yet.
    alphaInput.setText(QStringLiteral("0.5"));
    Q_EMIT alphaInput.textEdited(alphaInput.text());
    WorldTagChange tagChange;
    QString tagError;
    CHECK(world.PlanProjectTagChange(QStringLiteral("Stage.Marker"), {}, tagChange, tagError) == false);
    CHECK(tagError.contains(QStringLiteral("Material window has unapplied edits")) == true);
    Find<QPushButton>(dialog, QStringLiteral("materialReset")).click();
    CHECK(world.PlanProjectTagChange(QStringLiteral("Stage.Marker"), {}, tagChange, tagError) == false);
    CHECK(tagError.contains(QStringLiteral("is not a project tag")) == true);
    REQUIRE(dialog.close() == true);
    CHECK(jobs.isEmpty() == true);
    CHECK(renderer.isVisible() == false);
    CHECK(code.isVisible() == false);
    REQUIRE(window.close() == true);
}
