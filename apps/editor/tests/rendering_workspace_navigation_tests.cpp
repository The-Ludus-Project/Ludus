// Rendering workspace RW2 in the native shell: a clean project with the shipped visibility and
// secondary rays template, Graph, Code and World together with Properties hidden. Opens Generate of
// the nested trace pass from the canvas, pins it, inspects another instance, returns with Back and
// reaches the same stage from Shader Explorer and the View menu.
#include "internal/code_document_tab.h"
#include "internal/code_editor.h"
#include "internal/code_editor_area.h"
#include "internal/controller.h"
#include "internal/document_well.h"
#include "internal/main_window.h"
#include "internal/render_graph_canvas.h"
#include "internal/render_graph_document.h"
#include "internal/render_graph_shader_explorer_window.h"
#include "internal/render_graph_shader_navigation.h"
#include "internal/render_graph_stage_bar.h"
#include "internal/renderer_workspace.h"
#include "internal/world_workspace.h"

#include <ludus/foundation/base/types.h>

#include <catch2/catch_test_macros.hpp>

#include <QAction>
#include <QApplication>
#include <QByteArray>
#include <QDir>
#include <QDockWidget>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMenu>
#include <QString>
#include <QTemporaryDir>
#include <QTest>
#include <QTextCursor>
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
    T* childOrNull = parent.findChild<T*>(name);
    REQUIRE(childOrNull != nullptr);
    return *childOrNull;
}

void Capture(const MainWindow& window, const QString& name)
{
    const QString capture = qEnvironmentVariable("LUDUS_EDITOR_LAYOUT_CAPTURE");
    if (capture.isEmpty() == false)
    {
        REQUIRE(const_cast<MainWindow&>(window).grab().save(capture + QStringLiteral("-") + name +
                                                            QStringLiteral(".png")) == true);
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
}
