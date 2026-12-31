#include "filesystem_fixture.h"

// RG3 Renderer workspace: typed render-graph drafts, explicit save, mapped
// diagnostics and CLI/editor equivalence through the shared ludus_tools backend.
// Offscreen widgets prove document/job wiring, not GPU output or a node canvas.
#include "focus_fixture.h"
#include "internal/code_editor.h"
#include "internal/code_formatter.h"
#include "internal/controller.h"
#include "internal/document_well.h"
#include "internal/main_window.h"
#include "internal/render_graph_canvas.h"
#include "internal/render_graph_document.h"
#include "internal/render_graph_job.h"
#include "internal/render_graph_recovery_store.h"
#include "internal/render_graph_shader_interface.h"
#include "internal/renderer_workspace.h"
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
#    include "internal/preview_viewport.h"
#    include "internal/render_preview.h"
#endif
#include "internal/workspace_style.h"
#include "render_graph_helper_fixture.h"

#include <ludus/foundation/base/types.h>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <QAction>
#include <QApplication>
#include <QComboBox>
#include <QContextMenuEvent>
#include <QCoreApplication>
#include <QDialog>
#include <QDir>
#include <QDockWidget>
#include <QDoubleSpinBox>
#include <QFile>
#include <QFileInfo>
#include <QInputDialog>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QPixmap>
#include <QPlainTextEdit>
#include <QPoint>
#include <QPointer>
#include <QProcess>
#include <QProcessEnvironment>
#include <QPushButton>
#include <QRect>
#include <QSettings>
#include <QSignalSpy>
#include <QSpinBox>
#include <QStackedWidget>
#include <QStandardPaths>
#include <QTabWidget>
#include <QTemporaryDir>
#include <QTest>
#include <QTextCursor>
#include <QTimer>
#include <QToolButton>
#include <QTreeWidget>
#include <QVBoxLayout>

using namespace ludus::editor;
using namespace ludus::foundation;
namespace
{
constexpr int32 JOB_TIMEOUT_MILLISECONDS = 60000;
constexpr int32 CREATION_WORKSPACE_WIDTH = 1280;
constexpr int32 CREATION_WORKSPACE_HEIGHT = 800;
constexpr int32 CREATION_PROPERTIES_WIDTH = 320;
constexpr int32 MINIMUM_VISIBLE_CANVAS_WIDTH = 480;
const QString ROOT_GRAPH = QStringLiteral("main.lurender.json");
const QString LIBRARY = QStringLiteral("rasterize.lurender.json");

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

/// Copy a checked-in RG2 package into project/graphs.
QString MakePackage(const QTemporaryDir& project, const QString& fixture = QStringLiteral("offscreen"))
{
    const QDir source(QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT "/tests/sdk_consumer/rg2/") + fixture);
    const QString package = QDir(project.path()).filePath(QStringLiteral("graphs"));
    QStringList files = source.entryList({QStringLiteral("*.lurender.json")}, QDir::Files);
    for (const QString& shader : QDir(source.filePath(QStringLiteral("main_shaders"))).entryList(QDir::Files))
    {
        files.append(QStringLiteral("main_shaders/") + shader);
    }
    REQUIRE(files.contains(ROOT_GRAPH) == true);
    for (const QString& file : files)
    {
        WriteFile(QDir(package).filePath(file), ReadFile(source.filePath(file)));
    }
    QByteArray manifest = ReadFile(source.filePath(QStringLiteral("main.lushader.json.in")));
    manifest.replace("@RG2_TEST_PROFILES@", "[\"metal\", \"wgsl\"]");
    WriteFile(QDir(package).filePath(QStringLiteral("main.lushader.json")), manifest);
    return package;
}

// File, configuration and node are distinct named identities.
// NOLINTBEGIN(bugprone-easily-swappable-parameters)
QJsonObject
FindNode(RenderGraphDocument& inoutDocument, const QString& file, const QString& configuration, const QString& node)
{
    QJsonObject graph;
    REQUIRE(inoutDocument.GetGraph(file, graph) == true);
    const QJsonArray configurations = graph.value(QStringLiteral("configurations")).toArray();
    for (const QJsonValueConstRef entry : configurations)
    {
        if (entry.toObject().value(QStringLiteral("id")).toString() != configuration)
        {
            continue;
        }
        const QJsonArray nodes = entry.toObject().value(QStringLiteral("nodes")).toArray();
        for (const QJsonValueConstRef value : nodes)
        {
            if (value.toObject().value(QStringLiteral("id")).toString() == node)
            {
                return value.toObject();
            }
        }
    }
    return {};
}
// NOLINTEND(bugprone-easily-swappable-parameters)

/// Show the workspace's Properties panel in a window of its own and make that window active, as the shell does when it
/// takes the panel. Activation is explicit so that a test does not depend on which window an earlier test left active.
void HostPropertiesPanel(RendererWorkspace& inoutWorkspace, QWidget& inoutHost)
{
    QVBoxLayout* layout = new QVBoxLayout(&inoutHost);
    layout->addWidget(inoutWorkspace.TakeInspectorPanel(&inoutHost));
    inoutHost.show();
    inoutHost.activateWindow();
    REQUIRE(QTest::qWaitForWindowActive(&inoutHost) == true);
}

/// The stored canvas positions of the root graph's default configuration.
QJsonArray GetStoredPositions(RenderGraphDocument& inoutDocument)
{
    QJsonObject graph;
    REQUIRE(inoutDocument.GetGraph(ROOT_GRAPH, graph) == true);
    const QJsonObject configuration = graph.value(QStringLiteral("configurations")).toArray().at(0).toObject();
    return configuration.value(QStringLiteral("layout")).toObject().value(QStringLiteral("positions")).toArray();
}

QString FindPython()
{
    return QString::fromUtf8(LUDUS_TEST_PYTHON);
}

/// Run the installed CLI exactly as a user would, for equivalence with the editor job.
QByteArray RunToolCli(const QString& python, const QStringList& arguments)
{
    QProcess process;
    QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
    environment.insert(QStringLiteral("PYTHONPATH"), QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT "/scripts/python"));
    environment.insert(QStringLiteral("PYTHONDONTWRITEBYTECODE"), QStringLiteral("1"));
    process.setProcessEnvironment(environment);
    process.start(python,
                  QStringList{QStringLiteral("-m"), QStringLiteral("ludus_tools"), QStringLiteral("--json")} +
                      arguments);
    REQUIRE(process.waitForFinished(JOB_TIMEOUT_MILLISECONDS) == true);
    return process.readAllStandardOutput();
}

QByteArray RunCli(const QString& python, const QStringList& arguments)
{
    return RunToolCli(python, QStringList{QStringLiteral("render-graph")} + arguments);
}
} // namespace

TEST_CASE("Renderer creates a complete project-owned graph with New Graph", "[editor][render-graph][creation]")
{
    QTemporaryDir project;
    REQUIRE(project.isValid() == true);
    const QString root = QFileInfo(project.path()).canonicalFilePath();
    RendererWorkspace workspace({FindPython(), {}, QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT)});
    QPushButton* createFirstOrNull = workspace.findChild<QPushButton*>(QStringLiteral("renderGraphCreateFirst"));
    REQUIRE(createFirstOrNull != nullptr);
    // New Graph and Build & Preview are shell commands; their gates are the workspace's.
    CHECK(workspace.CanCreateGraph() == false);
    CHECK(workspace.CanBuild() == false);
    // Without a project, the empty page offers nothing to create into.
    CHECK(createFirstOrNull->isEnabled() == false);
    workspace.SetProject(root, 1);
    ApplyWorkspaceStyle(&workspace);
    workspace.resize(CREATION_WORKSPACE_WIDTH, CREATION_WORKSPACE_HEIGHT);
    workspace.show();
    QApplication::processEvents();
    const QString capture = qEnvironmentVariable("LUDUS_EDITOR_RENDER_GRAPH_CAPTURE");
    if (capture.isEmpty() == false)
    {
        REQUIRE(workspace.grab().save(capture + QStringLiteral("-empty.png")) == true);
    }
    // A project without graphs shows the engine default instead of an empty page; New Graph
    // stays available as a command.
    CHECK(workspace.CanCreateGraph() == true);
    CHECK(workspace.IsBuiltIn() == true);
    CHECK(createFirstOrNull->isVisible() == false);
    QSignalSpy finished(&workspace, &RendererWorkspace::JobFinished);
    QTimer::singleShot(0, &workspace, [&root]() {
        QDialog* dialogOrNull = qobject_cast<QDialog*>(QApplication::activeModalWidget());
        REQUIRE(dialogOrNull != nullptr);
        REQUIRE(dialogOrNull->findChild<QLabel*>(QStringLiteral("newRenderGraphDestination")) != nullptr);
        CHECK(dialogOrNull->findChild<QLabel*>(QStringLiteral("newRenderGraphDestination"))
                  ->text()
                  .contains(root + QStringLiteral("/graphs")) == true);
        QLineEdit* nameOrNull = dialogOrNull->findChild<QLineEdit*>(QStringLiteral("newRenderGraphName"));
        REQUIRE(nameOrNull != nullptr);
        nameOrNull->setText(QStringLiteral("MyGraph"));
        QComboBox* templateOrNull = dialogOrNull->findChild<QComboBox*>(QStringLiteral("newRenderGraphTemplate"));
        REQUIRE(templateOrNull != nullptr);
        CHECK(templateOrNull->findData(QStringLiteral("restir-di")) >= 0);
        dialogOrNull->accept();
    });
    CHECK(workspace.PromptNewGraph() == true);
    CHECK(workspace.CanCreateGraph() == false);
    // Repeated state publications for this project must not cancel creation.
    workspace.SetProject(project.path(), 1);
    REQUIRE(finished.wait(JOB_TIMEOUT_MILLISECONDS) == true);
    INFO(workspace.GetStatusText().toStdString());
    CHECK(workspace.GetDocument().IsLoaded() == true);
    CHECK(workspace.IsBuiltIn() == false);
    CHECK(workspace.GetDocument().IsDirty() == false);
    CHECK(workspace.GetDocument().GetFiles().size() == 7);
    CHECK(workspace.GetRuntimePackagePath().startsWith(root + QStringLiteral("/out/render-graph/")) == true);
    CHECK(QFileInfo(root + QStringLiteral("/graphs/MyGraph/main.lushader.json")).isFile() == true);
    CHECK(workspace.GetCanvas().GetNodeCount() > 0);
    CHECK(createFirstOrNull->isVisible() == false);
    CHECK(workspace.CanBuild() == true);
    CHECK(workspace.GetStatusText().contains(QStringLiteral("Build & Preview")) == true);
    workspace.SetBuildTools({}, {});
    CHECK(workspace.IsJobActive() == false);
    QApplication::processEvents();
    CHECK(workspace.GetCanvas().width() >= MINIMUM_VISIBLE_CANVAS_WIDTH);
    const QPoint sceneNodePositionPixel =
        workspace.GetCanvas().mapFromScene(workspace.GetCanvas().GetNodePosition(QStringLiteral("scene")));
    CHECK(workspace.GetCanvas().viewport()->rect().contains(sceneNodePositionPixel) == true);
    if (capture.isEmpty() == false)
    {
        REQUIRE(workspace.grab().save(capture + QStringLiteral("-created.png")) == true);
    }
    const QByteArray original = workspace.GetDocument().GetDraft(ROOT_GRAPH);
    CHECK(workspace.CreateGraph(QStringLiteral("MyGraph")) == false);
    CHECK(workspace.GetStatusText().contains(QStringLiteral("already exists")) == true);
    CHECK(workspace.GetDocument().GetDraft(ROOT_GRAPH) == original);
    CHECK(workspace.CreateGraph(QStringLiteral("../escape")) == false);
    CHECK(QFileInfo(root + QStringLiteral("/escape")).exists() == false);
    CHECK(workspace.GetDocument().GetDraft(ROOT_GRAPH) == original);
}

TEST_CASE("Renderer creation refuses linked graph directories and ignores cancelled callbacks",
          "[editor][render-graph][creation]")
{
    QTemporaryDir project;
    QTemporaryDir engine;
    REQUIRE(CreateTestSymbolicLink(engine.path(), QDir(project.path()).filePath(QStringLiteral("graphs"))) == true);
    RenderGraphCreation creation;
    const ToolingPaths tooling{FindPython(), {}, QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT)};
    QString error;
    CHECK(creation.Start(tooling, project.path(), QStringLiteral("Main"), 1, error) == false);
    CHECK(QDir(engine.path()).entryList(QDir::NoDotAndDotDot | QDir::AllEntries).isEmpty() == true);
#if defined(Q_OS_WIN)
    // Windows deletes a directory symlink with RemoveDirectory, not DeleteFile.
    REQUIRE(QDir(project.path()).rmdir(QStringLiteral("graphs")) == true);
#else
    REQUIRE(QFile::remove(QDir(project.path()).filePath(QStringLiteral("graphs"))) == true);
#endif
    QSignalSpy finished(&creation, &RenderGraphCreation::Finished);
    QSignalSpy created(&creation, &RenderGraphCreation::Created);
    QSignalSpy failed(&creation, &RenderGraphCreation::Failed);
    REQUIRE(creation.Start(tooling, project.path(), QStringLiteral("Main"), 1, error) == true);
    creation.Cancel();
    REQUIRE(finished.wait(JOB_TIMEOUT_MILLISECONDS) == true);
    CHECK(creation.IsActive() == false);
    CHECK(created.count() == 0);
    CHECK(failed.count() == 0);
}

TEST_CASE("New Graph builds and cooks with the project's SDK without manual shader paths",
          "[editor][render-graph][automatic-tools]")
{
    const QString python = FindPython();
    const QString compiler = QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT "/out/shader-tools/slang/bin/slangc");
    if (python.isEmpty() == true || QFileInfo(compiler).isExecutable() == false)
    {
        SKIP("Prepared pinned Slang is required for the automatic build integration test");
    }
    QTemporaryDir directory;
    const QString root = QFileInfo(directory.path()).canonicalFilePath();
    const QString sdk = QDir(root).filePath(QStringLiteral("selected-sdk"));
    const QString manifest = QDir(sdk).filePath(QStringLiteral("share/Ludus/LudusSdkManifest.json"));
    const QByteArray sdkIdentity = ReadFile(QStringLiteral(LUDUS_EDITOR_SDK_MANIFEST));
    WriteFile(manifest, sdkIdentity);
    tests::CopyRenderGraphBuildHelpers(QDir(sdk).filePath(QStringLiteral("lib/cmake/Ludus/shaders")));
    const QString project = QDir(root).filePath(QStringLiteral("Game"));
    const QByteArray created = RunToolCli(python,
                                          {QStringLiteral("project"),
                                           QStringLiteral("create"),
                                           project,
                                           QStringLiteral("--name"),
                                           QStringLiteral("Game"),
                                           QStringLiteral("--sdk"),
                                           sdk});
    INFO(created.toStdString());
    REQUIRE(QJsonDocument::fromJson(created).object().contains(QStringLiteral("error")) == false);

    QSettings preferences;
    preferences.setValue(QStringLiteral("renderGraph/helper"), QStringLiteral("/stale/other-project/helper"));
    preferences.setValue(QStringLiteral("renderGraph/compiler"), QStringLiteral("/stale/other-project/slangc"));
    RendererWorkspace workspace({python, {}, QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT)});
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    workspace.EnableWorldRendering();
#endif
    workspace.SetProject(project, 1);
    workspace.SetWorkerSocket({});
    // Stale preferences from another project are never overrides.
    CHECK(workspace.GetBuildSettings().ShouldOverrideTools == false);
    CHECK(workspace.GetBuildSettings().Tools.Compiler.isEmpty() == true);
    QSignalSpy finished(&workspace, &RendererWorkspace::JobFinished);
    REQUIRE(workspace.CreateGraph(QStringLiteral("Automatic")) == true);
    REQUIRE(finished.wait(JOB_TIMEOUT_MILLISECONDS) == true);
#if !defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    REQUIRE(workspace.BuildAndPreview() == true);
#endif
    // Native World rendering builds the newly created graph and starts its own worker. This cold build compiles every
    // stage of the graph. The whole case took up to 38 s on macOS sanitizer runners, and this build over 60 s on a
    // slower one.
    constexpr int32 COLD_BUILD_TIMEOUT_MILLISECONDS = 180000;
    const bool hasBuilt = finished.wait(COLD_BUILD_TIMEOUT_MILLISECONDS);
    INFO(workspace.GetStatusText().toStdString());
    REQUIRE(hasBuilt == true);
    const RenderGraphJobResult result = workspace.GetLastResult();
    INFO(result.Code.toStdString() + ": " + result.Message.toStdString());
    REQUIRE(result.IsSuccessful == true);
    CHECK(result.Payload.value(QStringLiteral("toolchain")).toObject().value(QStringLiteral("sdk")).toString() == sdk);
    CHECK(workspace.GetResolvedBuildTools().Compiler == compiler);
    CHECK(workspace.GetResolvedSdk() == sdk);
    CHECK(workspace.GetBuildSettings().ShouldOverrideTools == false);
    CHECK(QFileInfo(workspace.GetRuntimePackagePath()).isFile() == true);
    CHECK(ReadFile(manifest) == sdkIdentity);
    workspace.SetBuildTools(QStringLiteral("/advanced/helper"), QStringLiteral("/advanced/slangc"));
    CHECK(workspace.GetBuildSettings().ShouldOverrideTools == true);
    workspace.SetProject(root, 2);
    CHECK(workspace.GetBuildSettings().ShouldOverrideTools == false);
    CHECK(workspace.GetBuildSettings().Tools.Compiler.isEmpty() == true);
    CHECK(workspace.GetResolvedBuildTools().Compiler.isEmpty() == true);
}

TEST_CASE("RG3 editor canonical JSON matches the CLI's saved graph bytes", "[editor][render-graph]")
{
    QTemporaryDir project;
    REQUIRE(project.isValid() == true);
    const QString package = MakePackage(project);
    for (const QString& file : {ROOT_GRAPH, LIBRARY})
    {
        const QByteArray bytes = ReadFile(QDir(package).filePath(file));
        CHECK(EncodeCanonicalJson(QJsonDocument::fromJson(bytes).object()) == bytes);
    }
    // Python json.dumps(sort_keys=True, indent=2, ensure_ascii=True) spelling of edge cases.
    const QJsonObject edge{{QStringLiteral("b"), QJsonArray{}},
                           {QStringLiteral("a"), QStringLiteral("\u00e9\"\n")},
                           {QStringLiteral("c"), QJsonObject{}},
                           {QStringLiteral("d"), QJsonArray{-3, true, QJsonValue::Null}}};
    CHECK(EncodeCanonicalJson(edge) == QByteArray("{\n  \"a\": \"\\u00e9\\\"\\n\",\n  \"b\": [],\n  \"c\": {},\n"
                                                  "  \"d\": [\n    -3,\n    true,\n    null\n  ]\n}\n"));
}

TEST_CASE("RG3 render-graph edits stay drafts until an explicit save", "[editor][render-graph]")
{
    QTemporaryDir project;
    const QString package = MakePackage(project);
    const QByteArray saved = ReadFile(QDir(package).filePath(ROOT_GRAPH));
    RenderGraphDocument document;
    REQUIRE(document.Load(package, ROOT_GRAPH) == RenderGraphDocumentStatus::Ok);
    CHECK(document.GetFiles().size() == 6);
    QJsonObject camera = FindNode(document, ROOT_GRAPH, QStringLiteral("Default"), QStringLiteral("camera"));
    camera.insert(QStringLiteral("active"), false);
    REQUIRE(document.ReplaceNode(ROOT_GRAPH, QStringLiteral("Default"), camera) == RenderGraphDocumentStatus::Ok);
    CHECK(document.IsDirty() == true);
    CHECK(document.IsFileDirty(LIBRARY) == false);
    CHECK(ReadFile(QDir(package).filePath(ROOT_GRAPH)) == saved);
    const uint64 edited = document.GetRevision();
    REQUIRE(document.Undo() == true);
    // Undo back to saved content is clean at a newer revision.
    CHECK(document.IsDirty() == false);
    CHECK(document.GetRevision() > edited);
    REQUIRE(document.Redo() == true);
    QStringList written;
    REQUIRE(document.Save(written) == RenderGraphDocumentStatus::Ok);
    CHECK(written == QStringList{ROOT_GRAPH});
    CHECK(document.IsDirty() == false);
    const QByteArray disk = ReadFile(QDir(package).filePath(ROOT_GRAPH));
    CHECK(disk == document.GetDraft(ROOT_GRAPH));
    CHECK(QJsonDocument::fromJson(disk).object() != QJsonDocument::fromJson(saved).object());
    // Kind changes and unknown identities are not edits of an existing node.
    camera.insert(QStringLiteral("kind"), QStringLiteral("Scene"));
    CHECK(document.ReplaceNode(ROOT_GRAPH, QStringLiteral("Default"), camera) ==
          RenderGraphDocumentStatus::InvalidEdit);
    CHECK(document.RemoveNode(ROOT_GRAPH, QStringLiteral("Default"), QStringLiteral("missing")) ==
          RenderGraphDocumentStatus::InvalidEdit);
}

TEST_CASE("RG3 layout moves coalesce and node removal drops its connections", "[editor][render-graph]")
{
    QTemporaryDir project;
    const QString package = MakePackage(project);
    RenderGraphDocument document;
    REQUIRE(document.Load(package, ROOT_GRAPH) == RenderGraphDocumentStatus::Ok);
    const QByteArray original = document.GetDraft(ROOT_GRAPH);
    for (int32 step = 1; step <= 3; ++step)
    {
        REQUIRE(document.MoveNode(ROOT_GRAPH, QStringLiteral("Default"), QStringLiteral("camera"), step * 10, -step) ==
                RenderGraphDocumentStatus::Ok);
    }
    QJsonObject graph;
    REQUIRE(document.GetGraph(ROOT_GRAPH, graph) == true);
    const QJsonObject configuration = graph.value(QStringLiteral("configurations")).toArray().at(0).toObject();
    const QJsonArray positions =
        configuration.value(QStringLiteral("layout")).toObject().value(QStringLiteral("positions")).toArray();
    REQUIRE(positions.size() == 1);
    CHECK(positions.at(0).toObject().value(QStringLiteral("x")).toInt() == 30);
    REQUIRE(document.Undo() == true);
    CHECK(document.GetDraft(ROOT_GRAPH) == original);
    CHECK(document.CanUndo() == false);
    REQUIRE(document.RemoveNode(ROOT_GRAPH, QStringLiteral("Default"), QStringLiteral("camera")) ==
            RenderGraphDocumentStatus::Ok);
    REQUIRE(document.GetGraph(ROOT_GRAPH, graph) == true);
    const QJsonArray edges = graph.value(QStringLiteral("configurations"))
                                 .toArray()
                                 .at(0)
                                 .toObject()
                                 .value(QStringLiteral("edges"))
                                 .toArray();
    for (const QJsonValueConstRef edge : edges)
    {
        CHECK(edge.toObject().value(QStringLiteral("from")).toString().startsWith(QStringLiteral("camera.")) == false);
        CHECK(edge.toObject().value(QStringLiteral("to")).toString().startsWith(QStringLiteral("camera.")) == false);
    }
}

TEST_CASE("RG3 save refuses external changes and snapshots never touch saved sources", "[editor][render-graph]")
{
    QTemporaryDir project;
    const QString package = MakePackage(project);
    RenderGraphDocument document;
    REQUIRE(document.Load(package, ROOT_GRAPH) == RenderGraphDocumentStatus::Ok);
    const QString shader = QStringLiteral("main_shaders/color.slang");
    REQUIRE(document.SetText(shader, QByteArray("// draft\n") + document.GetDraft(shader)) ==
            RenderGraphDocumentStatus::Ok);
    const QString snapshot = QDir(project.path()).filePath(QStringLiteral("snapshot"));
    REQUIRE(QDir().mkpath(snapshot) == true);
    REQUIRE(document.WriteSnapshot(snapshot) == RenderGraphDocumentStatus::Ok);
    CHECK(ReadFile(QDir(snapshot).filePath(shader)).startsWith("// draft") == true);
    CHECK(ReadFile(QDir(package).filePath(shader)).startsWith("// draft") == false);
    CHECK(document.WriteSnapshot(snapshot) == RenderGraphDocumentStatus::InvalidEdit);
    WriteFile(QDir(package).filePath(shader), QByteArray("// external writer\n"));
    QStringList written;
    CHECK(document.Save(written) == RenderGraphDocumentStatus::Conflict);
    CHECK(written.isEmpty() == true);
    CHECK(ReadFile(QDir(package).filePath(shader)) == QByteArray("// external writer\n"));
    CHECK(document.IsDirty() == true);
    CHECK(document.SetText(QStringLiteral("unknown.slang"), {}) == RenderGraphDocumentStatus::NotFound);
}

TEST_CASE("RG3 build outputs stay inside a project opened through a symlink", "[editor][render-graph]")
{
    QTemporaryDir project;
    QTemporaryDir links;
    QTemporaryDir outside;
    REQUIRE(project.isValid() == true);
    REQUIRE(links.isValid() == true);
    REQUIRE(outside.isValid() == true);
    static_cast<void>(MakePackage(project));
    const QString link = QDir(links.path()).filePath(QStringLiteral("project"));
    if (CreateTestSymbolicLink(project.path(), link) == false)
    {
        SKIP("this file system cannot create a directory symlink");
    }
    const QString root = QFileInfo(project.path()).canonicalFilePath();
    REQUIRE(root.isEmpty() == false);
    REQUIRE(QFileInfo(link).canonicalFilePath() == root);
    REQUIRE(QDir::cleanPath(link) != root);

    RendererWorkspace workspace({FindPython(), {}, QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT)});
    workspace.SetProject(link, 5);
    REQUIRE(workspace.OpenGraph(QDir(link).filePath(QStringLiteral("graphs/") + ROOT_GRAPH)) == true);
    const QString runtime = workspace.GetRuntimePackagePath();
    INFO(runtime.toStdString());
    CHECK(runtime == QDir(root).filePath(QStringLiteral("out/render-graph/graphs/main/main.lurgrt")));

    // A package outside the project has no build tree there, so Build refuses to start.
    const QString foreign = MakePackage(outside);
    REQUIRE(workspace.GetDocument().Load(QFileInfo(foreign).canonicalFilePath(), ROOT_GRAPH) ==
            RenderGraphDocumentStatus::Ok);
    CHECK(workspace.GetRuntimePackagePath().isEmpty() == true);
    CHECK(workspace.Build() == false);
    CHECK(QFileInfo::exists(QDir(root).filePath(QStringLiteral("out"))) == false);
}

TEST_CASE("Preview build failures expose the current graph problem and ignore stale failures", "[editor][render-graph]")
{
    const QString python = FindPython();
    REQUIRE(python.isEmpty() == false);
    QTemporaryDir project;
    REQUIRE(project.isValid() == true);
    const QString package = MakePackage(project);
    const QString path = QDir(package).filePath(LIBRARY);
    QJsonObject library = QJsonDocument::fromJson(ReadFile(path)).object();
    QJsonArray configurations = library.value(QStringLiteral("configurations")).toArray();
    QJsonObject configuration = configurations.at(0).toObject();
    QJsonArray outputs = configuration.value(QStringLiteral("outputs")).toArray();
    QJsonObject output = outputs.at(0).toObject();
    output.remove(QStringLiteral("required"));
    outputs[0] = output;
    configuration.insert(QStringLiteral("outputs"), outputs);
    configurations[0] = configuration;
    library.insert(QStringLiteral("configurations"), configurations);
    WriteFile(path, QJsonDocument(library).toJson());
    RendererWorkspace workspace({python, {}, QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT)});
    workspace.SetProject(project.path(), 1);
    REQUIRE(workspace.OpenGraph(QDir(package).filePath(ROOT_GRAPH)) == true);
    const QString helper = QDir(project.path()).filePath(QStringLiteral("shader-helper"));
    tests::CopyRenderGraphBuildHelpers(helper);
    // The malformed interface is rejected before compiler invocation. Use a known local
    // executable for tool hashing so this regression needs no installed shader compiler.
    workspace.SetBuildTools(helper, python);
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    RenderPreview source;
    PreviewViewport viewport(&source);
    viewport.UseProjectGraph(workspace);
#endif
    QSignalSpy finished(&workspace, &RendererWorkspace::JobFinished);
    REQUIRE(workspace.BuildAndPreview() == true);
    REQUIRE(finished.wait(JOB_TIMEOUT_MILLISECONDS) == true);
    const RenderGraphJobResult failure = workspace.GetLastResult();
    INFO(failure.Message.toStdString());
    REQUIRE(failure.IsSuccessful == false);
    CHECK(failure.Code == QStringLiteral("RenderGraphSchema"));
    CHECK(workspace.GetRenderProblem().contains(failure.Code) == true);
    CHECK(workspace.GetRenderProblem().contains(QStringLiteral("required")) == true);
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    QCoreApplication::processEvents();
    CHECK(source.Start() == false);
    CHECK(source.Status().contains(failure.Code) == true);
#endif
    RenderGraphJobResult stale = failure;
    stale.Request.InputIdentity = QByteArrayLiteral("superseded graph inputs");
    stale.Message = QStringLiteral("stale failure must not replace the current problem");
    workspace.AcceptResult(stale);
    CHECK(workspace.GetRenderProblem().contains(stale.Message) == false);
    QTemporaryDir nextProject;
    REQUIRE(nextProject.isValid() == true);
    workspace.SetProject(nextProject.path(), 2);
    workspace.AcceptResult(failure);
    CHECK(workspace.GetRenderProblem().isEmpty() == true);
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    QCoreApplication::processEvents();
    CHECK(source.Start() == false);
    CHECK(source.Status().contains(failure.Code) == false);
#endif
}

TEST_CASE("RG3 Renderer workspace maps CLI errors and matches CLI plans", "[editor][render-graph]")
{
    const QString python = FindPython();
    if (python.isEmpty() == true)
    {
        SKIP("python3 is required to run the shared render-graph backend");
    }
    QTemporaryDir project;
    const QString package = MakePackage(project);
    RendererWorkspace workspace({python, {}, QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT)});
    workspace.SetProject(project.path(), 7);
    REQUIRE(workspace.OpenGraph(QDir(package).filePath(ROOT_GRAPH)) == true);
    QSignalSpy finished(&workspace, &RendererWorkspace::JobFinished);

    // CLI/editor equivalence: the editor's draft-snapshot plan equals the CLI plan for saved sources.
    REQUIRE(workspace.Validate() == true);
    REQUIRE(finished.wait(JOB_TIMEOUT_MILLISECONDS) == true);
    REQUIRE(workspace.GetLastResult().IsSuccessful == true);
    const RenderGraphJobResult cli = RenderGraphJob::ParseOutput({},
                                                                 RunCli(python,
                                                                        {QStringLiteral("dump"),
                                                                         QDir(package).filePath(ROOT_GRAPH),
                                                                         QStringLiteral("--root"),
                                                                         package,
                                                                         QStringLiteral("--resource-uses")}),
                                                                 0);
    REQUIRE(cli.IsSuccessful == true);
    CHECK(workspace.GetLastResult().Payload == cli.Payload);
    CHECK(QDir(QDir(project.path()).filePath(QStringLiteral("out/render-graph/drafts"))).isEmpty() == true);

    // A draft error in an imported library maps back to its authored node; disk is unchanged.
    const QByteArray library = ReadFile(QDir(package).filePath(LIBRARY));
    RenderGraphDocument& document = workspace.GetDocument();
    QJsonObject draw = FindNode(document, LIBRARY, QStringLiteral("ColorAndDepth"), QStringLiteral("draw"));
    draw.insert(QStringLiteral("depth_load"), QStringLiteral("Load"));
    REQUIRE(document.ReplaceNode(LIBRARY, QStringLiteral("ColorAndDepth"), draw) == RenderGraphDocumentStatus::Ok);
    REQUIRE(workspace.Validate() == true);
    REQUIRE(finished.wait(JOB_TIMEOUT_MILLISECONDS) == true);
    const RenderGraphJobResult failure = workspace.GetLastResult();
    CHECK(failure.IsSuccessful == false);
    CHECK(failure.Code == QStringLiteral("RenderGraphInitialization"));
    CHECK(failure.Location.value(QStringLiteral("instance")).toString() == QStringLiteral("Main/raster/draw"));
    CHECK(ReadFile(QDir(package).filePath(LIBRARY)) == library);
    REQUIRE(workspace.GetDiagnosticCount() == 1);
    QTimer::singleShot(0, &workspace, []() {
        QDialog* dialogOrNull = qobject_cast<QDialog*>(QApplication::activeModalWidget());
        REQUIRE(dialogOrNull != nullptr);
        dialogOrNull->reject();
    });
    REQUIRE(workspace.ActivateDiagnostic(0) == true);
    CHECK(workspace.GetSelection() == QStringLiteral("rasterize.lurender.json#ColorAndDepth/draw"));

    // Shader diagnostics open the authored function line; generated wrappers open their manifest owner.
    RenderGraphJobResult shader = failure;
    shader.Code = QStringLiteral("RenderGraphBuildShader");
    shader.Location = QJsonObject{{QStringLiteral("source"), QStringLiteral("main_shaders/geometry.slang")},
                                  {QStringLiteral("line"), 3}};
    shader.Diagnostics =
        QJsonArray{QJsonObject{{QStringLiteral("severity"), QStringLiteral("error")},
                               {QStringLiteral("message"), QStringLiteral("undefined identifier")},
                               {QStringLiteral("program"), QStringLiteral("Geometry")},
                               {QStringLiteral("target"), QStringLiteral("metal")},
                               {QStringLiteral("location"),
                                QJsonObject{{QStringLiteral("generated"), QStringLiteral("wrapper.slang")},
                                            {QStringLiteral("program"), QStringLiteral("Geometry")},
                                            {QStringLiteral("line"), 9}}}}};
    workspace.AcceptResult(shader);
    REQUIRE(workspace.GetDiagnosticCount() == 2);
    REQUIRE(workspace.ActivateDiagnostic(0) == true);
    CHECK(workspace.GetSourceFile() == QStringLiteral("main_shaders/geometry.slang"));
    CHECK(workspace.GetSourceLine() == 3);
    REQUIRE(workspace.ActivateDiagnostic(1) == true);
    CHECK(workspace.GetSourceFile() == QStringLiteral("main.lushader.json"));
    CHECK(QString::fromUtf8(document.GetDraft(QStringLiteral("main.lushader.json")))
              .split(QLatin1Char('\n'))
              .at(workspace.GetSourceLine() - 1)
              .contains(QStringLiteral("\"Geometry\"")) == true);

    // A stale request never replaces current diagnostics.
    RenderGraphJobResult stale = shader;
    stale.Request.Request += 100;
    stale.Code = QStringLiteral("RenderGraphStale");
    workspace.AcceptResult(stale);
    CHECK(workspace.GetLastResult().Code == QStringLiteral("RenderGraphBuildShader"));

    // Saving publishes exactly the draft; the CLI then reports the same mapped failure.
    REQUIRE(workspace.Save() == true);
    const RenderGraphJobResult saved = RenderGraphJob::ParseOutput(
        {},
        RunCli(python,
               {QStringLiteral("validate"), QDir(package).filePath(ROOT_GRAPH), QStringLiteral("--root"), package}),
        1);
    CHECK(saved.Code == failure.Code);
    CHECK(saved.Location == failure.Location);
    CHECK(saved.Message == failure.Message);
}

TEST_CASE("RG3 a real compiler error opens the authored shader line", "[editor][render-graph]")
{
    const QString python = FindPython();
    const QString compiler = QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT "/out/shader-tools/slang/bin/slangc");
    if (python.isEmpty() == true || QFileInfo(compiler).isExecutable() == false)
    {
        SKIP("python3 and the pinned slangc (./scripts/shader-probe bootstrap) are required");
    }
    QTemporaryDir project;
    const QString package = MakePackage(project);
    // The helper directory has the installed SDK layout: shader drivers beside their locks.
    const QDir helper(QDir(project.path()).filePath(QStringLiteral("sdk")));
    tests::CopyRenderGraphBuildHelpers(helper.path());
    // An undefined identifier on line 3 of the authored color function.
    const QString color = QDir(package).filePath(QStringLiteral("main_shaders/color.slang"));
    QByteArray broken = ReadFile(color);
    REQUIRE(broken.split('\n').at(2).contains("value.Color") == true);
    broken.replace("value.Color", "undefinedColor");
    WriteFile(color, broken);

    // The build tree is derived relative to the project root; use the canonical temporary path.
    const QString root = QFileInfo(project.path()).canonicalFilePath();
    RendererWorkspace workspace({python, {}, QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT)});
    workspace.SetProject(root, 3);
    workspace.SetBuildTools(helper.path(), compiler);
    REQUIRE(workspace.OpenGraph(QDir(root).filePath(QStringLiteral("graphs/") + ROOT_GRAPH)) == true);
    QSignalSpy finished(&workspace, &RendererWorkspace::JobFinished);
    REQUIRE(workspace.Build() == true);
    REQUIRE(finished.wait(JOB_TIMEOUT_MILLISECONDS) == true);
    // The pinned compiler's report arrives through compile_shader.py's prefixed stderr line.
    const RenderGraphJobResult failure = workspace.GetLastResult();
    INFO(failure.Code.toStdString() + ": " + failure.Message.toStdString());
    CHECK(failure.Code == QStringLiteral("RenderGraphBuildShader"));
    CHECK(failure.Message.contains(QStringLiteral("Ludus shader build: main_shaders/color.slang(3)")) == true);
    // Slang's caret under `undefinedColor` in "    return undefinedColor;" adds its range.
    CHECK(failure.Location == QJsonObject{{QStringLiteral("source"), QStringLiteral("main_shaders/color.slang")},
                                          {QStringLiteral("line"), 3},
                                          {QStringLiteral("column"), 12},
                                          {QStringLiteral("length"), 14}});
    REQUIRE(workspace.GetDiagnosticCount() >= 1);
    REQUIRE(workspace.ActivateDiagnostic(0) == true);
    CHECK(workspace.GetSourceFile() == QStringLiteral("main_shaders/color.slang"));
    CHECK(workspace.GetSourceLine() == 3);
    CHECK(workspace.GetSourceColumn() == 12);
    const CodeEditor* sourceOrNull = workspace.findChild<CodeEditor*>(QStringLiteral("renderGraphSource"));
    REQUIRE(sourceOrNull != nullptr);
    REQUIRE(sourceOrNull->GetDiagnosticCount() >= 1);
    CHECK(sourceOrNull->GetDiagnosticRange(0).selectedText() == QStringLiteral("undefinedColor"));
    CHECK(sourceOrNull->AreDiagnosticsCurrent() == true);
}

TEST_CASE("Shader diagnostics mark the Source editor and jump to their column", "[editor][render-graph][source-editor]")
{
    const QString python = FindPython();
    if (python.isEmpty() == true)
    {
        SKIP("python3 is required to run the shared render-graph backend");
    }
    QTemporaryDir project;
    const QString package = MakePackage(project);
    RendererWorkspace workspace({python, {}, QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT)});
    workspace.SetProject(project.path(), 7);
    REQUIRE(workspace.OpenGraph(QDir(package).filePath(ROOT_GRAPH)) == true);
    QSignalSpy finished(&workspace, &RendererWorkspace::JobFinished);
    REQUIRE(workspace.Validate() == true);
    REQUIRE(finished.wait(JOB_TIMEOUT_MILLISECONDS) == true);
    CodeEditor* sourceOrNull = workspace.findChild<CodeEditor*>(QStringLiteral("renderGraphSource"));
    REQUIRE(sourceOrNull != nullptr);

    // A failure for the captured request: "    RasterVarying result;" is line 3 of geometry.
    const QString geometry = QStringLiteral("main_shaders/geometry.slang");
    const QJsonObject token{{QStringLiteral("source"), geometry},
                            {QStringLiteral("line"), 3},
                            {QStringLiteral("column"), 19},
                            {QStringLiteral("length"), 6}};
    const auto makeDiagnostic = [](const QString& severity, const QString& target, const QJsonObject& location) {
        return QJsonObject{{QStringLiteral("severity"), severity},
                           {QStringLiteral("message"), QStringLiteral("undefined identifier")},
                           {QStringLiteral("program"), QStringLiteral("Geometry")},
                           {QStringLiteral("target"), target},
                           {QStringLiteral("location"), location}};
    };
    RenderGraphJobResult shader = workspace.GetLastResult();
    shader.IsSuccessful = false;
    shader.Payload = {};
    shader.Code = QStringLiteral("RenderGraphBuildShader");
    shader.Message = QStringLiteral("shader helper: compiler output");
    shader.Location = token;
    shader.Diagnostics = QJsonArray{
        makeDiagnostic(QStringLiteral("error"), QStringLiteral("metal"), token),
        makeDiagnostic(QStringLiteral("error"), QStringLiteral("glsl"), token),
        makeDiagnostic(QStringLiteral("warning"),
                       QStringLiteral("metal"),
                       QJsonObject{{QStringLiteral("source"), geometry}, {QStringLiteral("line"), 1}}),
        makeDiagnostic(QStringLiteral("error"),
                       QStringLiteral("metal"),
                       QJsonObject{{QStringLiteral("source"), QStringLiteral("main_shaders/color.slang")},
                                   {QStringLiteral("line"), 2}}),
    };
    workspace.AcceptResult(shader);
    REQUIRE(workspace.GetDiagnosticCount() == 5);
    // Row 0 summarizes the compiler rows; activating a row places the caret on its token.
    REQUIRE(workspace.ActivateDiagnostic(1) == true);
    CHECK(workspace.GetSourceFile() == geometry);
    CHECK(workspace.GetSourceLine() == 3);
    CHECK(workspace.GetSourceColumn() == 19);
    // The repeated target report is shown once; the other file's message is not marked here.
    REQUIRE(sourceOrNull->GetDiagnosticCount() == 2);
    CHECK(sourceOrNull->AreDiagnosticsCurrent() == true);
    CHECK(sourceOrNull->GetDiagnosticRange(0).selectedText() == QStringLiteral("result"));
    CHECK(sourceOrNull->DescribeLineDiagnostics(0) == QStringLiteral("Warning: undefined identifier"));

    // Typing keeps the marker on its token but marks the report out of date.
    QTextCursor start(sourceOrNull->document());
    sourceOrNull->setTextCursor(start);
    QTest::keyClicks(sourceOrNull, QStringLiteral("x"));
    CHECK(workspace.GetDocument().GetDraft(geometry).startsWith("x") == true);
    CHECK(sourceOrNull->AreDiagnosticsCurrent() == false);
    CHECK(sourceOrNull->GetDiagnosticRange(0).selectedText() == QStringLiteral("result"));

    // Another file shows its own messages, already out of date since the sources changed.
    REQUIRE(workspace.ActivateDiagnostic(4) == true);
    CHECK(workspace.GetSourceFile() == QStringLiteral("main_shaders/color.slang"));
    REQUIRE(sourceOrNull->GetDiagnosticCount() == 1);
    CHECK(sourceOrNull->AreDiagnosticsCurrent() == false);

    // A successful result for the edited sources clears the markers. A result for the sources before the edit would be
    // superseded and never publish, so validate the current draft first.
    REQUIRE(workspace.Validate() == true);
    REQUIRE(finished.wait(JOB_TIMEOUT_MILLISECONDS) == true);
    RenderGraphJobResult success = workspace.GetLastResult();
    success.IsSuccessful = true;
    success.Code.clear();
    success.Diagnostics = {};
    workspace.AcceptResult(success);
    CHECK(sourceOrNull->GetDiagnosticCount() == 0);
}

TEST_CASE("RG3 Renderer tab joins the main window document actions", "[editor][render-graph]")
{
    EditorController controller({});
    QTemporaryDir settings;
    MainWindow window(&controller, nullptr, QDir(settings.path()).filePath(QStringLiteral("layout.ini")));
    RendererWorkspace* workspace = window.findChild<RendererWorkspace*>(QStringLiteral("rendererWorkspace"));
    REQUIRE(workspace != nullptr);
    CHECK(workspace->CanSave() == false);
    CHECK(workspace->ConfirmDiscard() == true);
    CHECK(workspace->Validate() == false);
}

TEST_CASE("Renderer graph ownership follows the project descriptor rather than its CMake source folder",
          "[editor][render-graph][creation]")
{
    QTemporaryDir project;
    const QString descriptor = QDir(project.path()).filePath(QStringLiteral("ludus.project.json"));
    WriteFile(descriptor, QByteArrayLiteral(R"json({"version":1,"name":"Game","provider":"cmake",
"source_dir":"code","preset":"linux-clang-development","target":"app","run":{"cwd":".","args":[]}})json"));
    REQUIRE(QDir().mkpath(QDir(project.path()).filePath(QStringLiteral("code"))) == true);
    EditorController controller({FindPython(), {}, QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT)});
    MainWindow window(&controller, nullptr, QDir(project.path()).filePath(QStringLiteral("layout.ini")));
    controller.OpenProject(descriptor);
    RendererWorkspace* workspaceOrNull = window.findChild<RendererWorkspace*>(QStringLiteral("rendererWorkspace"));
    REQUIRE(workspaceOrNull != nullptr);
    QSignalSpy finished(workspaceOrNull, &RendererWorkspace::JobFinished);
    REQUIRE(workspaceOrNull->CreateGraph(QStringLiteral("Main")) == true);
    REQUIRE(finished.wait(JOB_TIMEOUT_MILLISECONDS) == true);
    CHECK(workspaceOrNull->GetDocument().IsLoaded() == true);
    CHECK(QFileInfo(QDir(project.path()).filePath(QStringLiteral("graphs/Main/main.lurender.json"))).isFile() == true);
    CHECK(QDir(QDir(project.path()).filePath(QStringLiteral("code")))
              .entryList(QDir::NoDotAndDotDot | QDir::AllEntries)
              .isEmpty() == true);
}

TEST_CASE("External graph saves refresh a clean draft as one undoable revision",
          "[editor][render-graph][source-editor]")
{
    QTemporaryDir project;
    const QString package = MakePackage(project);
    RenderGraphDocument document;
    REQUIRE(document.Load(package, ROOT_GRAPH) == RenderGraphDocumentStatus::Ok);
    const QString shader = QStringLiteral("main_shaders/color.slang");
    const QByteArray original = document.GetDraft(shader);
    bool hasChanged = true;
    REQUIRE(document.RefreshFromDisk(hasChanged) == RenderGraphDocumentStatus::Ok);
    CHECK(hasChanged == false);
    CHECK(document.GetRevision() == 0);
    const QByteArray external = QByteArray("// external save\n") + original;
    WriteFile(QDir(package).filePath(shader), external);
    REQUIRE(document.RefreshFromDisk(hasChanged) == RenderGraphDocumentStatus::Ok);
    CHECK(hasChanged == true);
    CHECK(document.GetDraft(shader) == external);
    CHECK(document.GetSaved(shader) == external);
    CHECK(document.IsDirty() == false);
    CHECK(document.GetRevision() == 1);
    REQUIRE(document.Undo() == true);
    CHECK(document.GetDraft(shader) == original);
    CHECK(document.IsDirty() == true);
    const uint64 revision = document.GetRevision();
    WriteFile(QDir(package).filePath(shader), QByteArray("// another external save\n") + external);
    CHECK(document.RefreshFromDisk(hasChanged) == RenderGraphDocumentStatus::Conflict);
    CHECK(hasChanged == false);
    CHECK(document.GetRevision() == revision);
    CHECK(document.GetDraft(shader) == original);
    CHECK(document.GetSaved(shader) == external);
}

TEST_CASE("External source refresh preserves a draft when files exceed admission limits",
          "[editor][render-graph][source-editor]")
{
    QTemporaryDir project;
    const QString package = MakePackage(project);
    RenderGraphDocument document;
    REQUIRE(document.Load(package, ROOT_GRAPH) == RenderGraphDocumentStatus::Ok);
    const QString shader = QStringLiteral("main_shaders/color.slang");
    const QByteArray original = document.GetDraft(shader);
    WriteFile(QDir(package).filePath(shader), QByteArray(RenderGraphDocument::MAX_FILE_BYTES + 1, 'x'));
    bool hasChanged = true;
    CHECK(document.RefreshFromDisk(hasChanged) == RenderGraphDocumentStatus::Capacity);
    CHECK(hasChanged == false);
    CHECK(document.GetDraft(shader) == original);
    CHECK(document.GetRevision() == 0);
}

TEST_CASE("Renderer validation automatically captures external shader saves", "[editor][render-graph][source-editor]")
{
    QTemporaryDir project;
    const QString package = MakePackage(project);
    RendererWorkspace workspace({FindPython(), {}, QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT)});
    workspace.SetProject(project.path(), 1);
    REQUIRE(workspace.OpenGraph(QDir(package).filePath(ROOT_GRAPH)) == true);
    const QString shader = QStringLiteral("main_shaders/color.slang");
    const QByteArray external = QByteArray("// external save\n") + workspace.GetDocument().GetDraft(shader);
    WriteFile(QDir(package).filePath(shader), external);
    QSignalSpy finished(&workspace, &RendererWorkspace::JobFinished);
    REQUIRE(workspace.Validate() == true);
    CHECK(workspace.GetDocument().GetDraft(shader) == external);
    CHECK(workspace.GetDocument().IsDirty() == false);
    REQUIRE(finished.wait(JOB_TIMEOUT_MILLISECONDS) == true);
    INFO(workspace.GetLastResult().Code.toStdString() + ": " + workspace.GetLastResult().Message.toStdString());
    CHECK(workspace.GetLastResult().IsSuccessful == true);
    CHECK(workspace.GetLastResult().Request.Revision == workspace.GetDocument().GetRevision());
}

TEST_CASE("Code editor handoff cancellation retains unsaved source draft", "[editor][render-graph][source-editor]")
{
    QTemporaryDir project;
    const QString package = MakePackage(project);
    RendererWorkspace workspace({});
    workspace.SetProject(project.path(), 1);
    REQUIRE(workspace.OpenGraph(QDir(package).filePath(ROOT_GRAPH)) == true);
    QComboBox* selectorOrNull = workspace.findChild<QComboBox*>(QStringLiteral("renderGraphSourceFile"));
    QPlainTextEdit* sourceOrNull = workspace.findChild<QPlainTextEdit*>(QStringLiteral("renderGraphSource"));
    REQUIRE(selectorOrNull != nullptr);
    REQUIRE(sourceOrNull != nullptr);
    const QString shader = QStringLiteral("main_shaders/color.slang");
    selectorOrNull->setCurrentText(shader);
    const QByteArray original = workspace.GetDocument().GetDraft(shader);
    const QString pending = QStringLiteral("// unapplied\n") + sourceOrNull->toPlainText();
    sourceOrNull->moveCursor(QTextCursor::Start);
    sourceOrNull->insertPlainText(QStringLiteral("// unapplied\n"));
    const QString capture = qEnvironmentVariable("LUDUS_EDITOR_SOURCE_EDITOR_CAPTURE");
    if (capture.isEmpty() == false)
    {
        ApplyWorkspaceStyle(&workspace);
        workspace.resize(1500, 900);
        QTabWidget* tabsOrNull = workspace.findChild<QTabWidget*>();
        REQUIRE(tabsOrNull != nullptr);
        tabsOrNull->setCurrentIndex(1);
        workspace.show();
        QApplication::processEvents();
        REQUIRE(workspace.grab().save(capture) == true);
    }
    QTimer::singleShot(0, &workspace, []() {
        QMessageBox* questionOrNull = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
        if (questionOrNull != nullptr)
        {
            // An edited project graph is saved first; only a built-in graph offers to create a copy.
            const QPushButton* proceedOrNull =
                questionOrNull->findChild<QPushButton*>(QStringLiteral("rendererOpenSourceConfirm"));
            CHECK((proceedOrNull != nullptr && proceedOrNull->text() == QStringLiteral("Save and Open")));
            questionOrNull->done(QMessageBox::Cancel);
        }
    });
    CHECK(workspace.OpenSourceInCodeEditor() == false);
    CHECK(sourceOrNull->toPlainText() == pending);
    CHECK(workspace.GetDocument().GetDraft(shader) == pending.toUtf8());
    CHECK(ReadFile(QDir(package).filePath(shader)) == original);
    CHECK(workspace.ReloadSourcesFromDisk() == true);
    CHECK(sourceOrNull->toPlainText() == pending);
}

TEST_CASE("Subgraph creation binds a new library in one undoable draft", "[editor][render-graph][subgraph]")
{
    QTemporaryDir project;
    const QString package = MakePackage(project);
    RenderGraphDocument document;
    REQUIRE(document.Load(package, ROOT_GRAPH) == RenderGraphDocumentStatus::Ok);
    const QByteArray original = document.GetDraft(ROOT_GRAPH);
    const QString asset = QStringLiteral("Raytracing.lurender.json");
    REQUIRE(document.CreateSubgraph(ROOT_GRAPH,
                                    QStringLiteral("Default"),
                                    QStringLiteral("raytracing"),
                                    QStringLiteral("Raytracing")) == RenderGraphDocumentStatus::Ok);
    CHECK(QFileInfo::exists(QDir(package).filePath(asset)) == false);
    CHECK(FindNode(document, ROOT_GRAPH, QStringLiteral("Default"), QStringLiteral("raytracing"))
              .value(QStringLiteral("asset"))
              .toString() == asset);
    QJsonObject graph;
    REQUIRE(document.GetGraph(asset, graph) == true);
    CHECK(graph.value(QStringLiteral("default")).toString() == QStringLiteral("Default"));
    CHECK(graph.value(QStringLiteral("configurations"))
              .toArray()
              .at(0)
              .toObject()
              .value(QStringLiteral("nodes"))
              .toArray()
              .isEmpty() == true);
    REQUIRE(document.Undo() == true);
    CHECK(document.GetFiles().contains(asset) == false);
    CHECK(document.GetDraft(ROOT_GRAPH) == original);
    CHECK(document.IsDirty() == false);
    REQUIRE(document.Redo() == true);
    QStringList written;
    REQUIRE(document.Save(written) == RenderGraphDocumentStatus::Ok);
    CHECK(ReadFile(QDir(package).filePath(asset)) == document.GetDraft(asset));
    const QJsonObject report = QJsonDocument::fromJson(RunToolCli(FindPython(),
                                                                  {QStringLiteral("render-graph"),
                                                                   QStringLiteral("validate"),
                                                                   QDir(package).filePath(asset),
                                                                   QStringLiteral("--library")}))
                                   .object();
    CHECK(report.value(QStringLiteral("library")).toObject().value(QStringLiteral("validation")).toString() ==
          QStringLiteral("InterfacesOnly"));
    REQUIRE(document.Undo() == true);
    REQUIRE(document.Save(written) == RenderGraphDocumentStatus::Ok);
    CHECK(QFileInfo::exists(QDir(package).filePath(asset)) == false);
    CHECK(ReadFile(QDir(package).filePath(ROOT_GRAPH)) == original);
    REQUIRE(document.Redo() == true);
    REQUIRE(document.Save(written) == RenderGraphDocumentStatus::Ok);
    RenderGraphDocument reopened;
    REQUIRE(reopened.Load(package, ROOT_GRAPH) == RenderGraphDocumentStatus::Ok);
    CHECK(reopened.GetDraft(asset) == document.GetDraft(asset));
}

TEST_CASE("Subgraph creation preserves existing sources and rejects unsafe names", "[editor][render-graph][subgraph]")
{
    QTemporaryDir project;
    const QString package = MakePackage(project);
    RenderGraphDocument document;
    REQUIRE(document.Load(package, ROOT_GRAPH) == RenderGraphDocumentStatus::Ok);
    const QByteArray original = document.GetDraft(ROOT_GRAPH);
    for (const QString& name : {QString(),
                                QStringLiteral("../escape"),
                                QStringLiteral("/absolute"),
                                QStringLiteral("sub/path"),
                                QStringLiteral("3name"),
                                QStringLiteral("bad.name"),
                                QString(64, QLatin1Char('a')),
                                QStringLiteral("RasterizeGraph")})
    {
        CHECK(document.CreateSubgraph(ROOT_GRAPH, QStringLiteral("Default"), QStringLiteral("newNode"), name) ==
              RenderGraphDocumentStatus::InvalidEdit);
        CHECK(document.GetDraft(ROOT_GRAPH) == original);
    }
    CHECK(document.CreateSubgraph(ROOT_GRAPH,
                                  QStringLiteral("Default"),
                                  QStringLiteral("raster"),
                                  QStringLiteral("rasterize")) == RenderGraphDocumentStatus::Conflict);
    CHECK(document.CreateSubgraph(ROOT_GRAPH,
                                  QStringLiteral("Default"),
                                  QStringLiteral("raster"),
                                  QStringLiteral("RASTERIZE")) == RenderGraphDocumentStatus::Conflict);
    CHECK(document.CreateSubgraph(ROOT_GRAPH,
                                  QStringLiteral("Default"),
                                  QStringLiteral("scene"),
                                  QStringLiteral("NewLibrary")) == RenderGraphDocumentStatus::InvalidEdit);
    REQUIRE(document.CreateSubgraph(ROOT_GRAPH,
                                    QStringLiteral("Default"),
                                    QStringLiteral("raster"),
                                    QStringLiteral("NewLibrary")) == RenderGraphDocumentStatus::Ok);
    // The new library has an empty interface, so rebinding drops every connection to the
    // rebound node and keeps the parent's unrelated connections.
    QJsonArray retainedEdges;
    for (const QJsonValueConstRef edge : QJsonDocument::fromJson(original)
                                             .object()
                                             .value(QStringLiteral("configurations"))
                                             .toArray()
                                             .at(0)
                                             .toObject()
                                             .value(QStringLiteral("edges"))
                                             .toArray())
    {
        const QJsonObject connection = edge.toObject();
        if (connection.value(QStringLiteral("from")).toString().startsWith(QStringLiteral("raster.")) == false &&
            connection.value(QStringLiteral("to")).toString().startsWith(QStringLiteral("raster.")) == false)
        {
            retainedEdges.append(connection);
        }
    }
    CHECK(retainedEdges.size() == 1);
    CHECK(QJsonDocument::fromJson(document.GetDraft(ROOT_GRAPH))
              .object()
              .value(QStringLiteral("configurations"))
              .toArray()
              .at(0)
              .toObject()
              .value(QStringLiteral("edges")) == retainedEdges);
    WriteFile(QDir(package).filePath(QStringLiteral("NewLibrary.lurender.json")), QByteArray("external"));
    QStringList written;
    CHECK(document.Save(written) == RenderGraphDocumentStatus::Conflict);
    CHECK(written.isEmpty() == true);
    CHECK(ReadFile(QDir(package).filePath(ROOT_GRAPH)) == original);
    CHECK(ReadFile(QDir(package).filePath(QStringLiteral("NewLibrary.lurender.json"))) == QByteArray("external"));
}

TEST_CASE("Create Subgraph opens an editable draft and Undo restores the root", "[editor][render-graph][subgraph]")
{
    QTemporaryDir project;
    const QString package = MakePackage(project);
    RendererWorkspace workspace({FindPython(), {}, QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT)});
    workspace.SetProject(project.path(), 1);
    REQUIRE(workspace.OpenGraph(QDir(package).filePath(ROOT_GRAPH)) == true);
    workspace.SetLivePreview(false);
    REQUIRE(workspace.SelectNode(ROOT_GRAPH, QStringLiteral("Default"), QStringLiteral("raster")) == true);
    QPushButton* createOrNull = workspace.findChild<QPushButton*>(QStringLiteral("renderGraphCreateSubgraph"));
    REQUIRE(createOrNull != nullptr);
    const QString selection = workspace.GetSelection();
    const uint64 revision = workspace.GetDocument().GetRevision();
    QTimer::singleShot(0, &workspace, []() {
        QInputDialog* dialogOrNull = qobject_cast<QInputDialog*>(QApplication::activeModalWidget());
        REQUIRE(dialogOrNull != nullptr);
        dialogOrNull->reject();
    });
    createOrNull->click();
    CHECK(workspace.GetSelection() == selection);
    CHECK(workspace.GetDocument().GetRevision() == revision);
    QTimer::singleShot(0, &workspace, []() {
        QInputDialog* dialogOrNull = qobject_cast<QInputDialog*>(QApplication::activeModalWidget());
        REQUIRE(dialogOrNull != nullptr);
        dialogOrNull->setTextValue(QStringLiteral("Raytracing"));
        dialogOrNull->accept();
    });
    createOrNull->click();
    RenderGraphCanvas* canvasOrNull = workspace.findChild<RenderGraphCanvas*>();
    REQUIRE(canvasOrNull != nullptr);
    CHECK(canvasOrNull->GetFile() == QStringLiteral("Raytracing.lurender.json"));
    CHECK(canvasOrNull->GetConfiguration() == QStringLiteral("Default"));
    CHECK(canvasOrNull->GetNodeCount() == 0);
    QPushButton* addOrNull = workspace.findChild<QPushButton*>(QStringLiteral("renderGraphAddNode"));
    REQUIRE(addOrNull != nullptr);
    addOrNull->click();
    CHECK(canvasOrNull->GetFile() == QStringLiteral("Raytracing.lurender.json"));
    CHECK(canvasOrNull->HasNode(QStringLiteral("scene")) == true);
    workspace.Undo();
    CHECK(canvasOrNull->GetNodeCount() == 0);
    CHECK(QFileInfo::exists(QDir(package).filePath(canvasOrNull->GetFile())) == false);
    workspace.Undo();
    CHECK(canvasOrNull->GetFile() == ROOT_GRAPH);
    workspace.Redo();
    REQUIRE(workspace.Save() == true);
    CHECK(QFileInfo::exists(QDir(package).filePath(QStringLiteral("Raytracing.lurender.json"))) == true);
}

TEST_CASE("Tree and canvas node menus navigate subgraphs and authored shaders", "[editor][render-graph][subgraph]")
{
    QTemporaryDir project;
    const QString package = MakePackage(project);
    RendererWorkspace workspace({FindPython(), {}, QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT)});
    workspace.resize(CREATION_WORKSPACE_WIDTH, CREATION_WORKSPACE_HEIGHT);
    workspace.SetProject(project.path(), 1);
    REQUIRE(workspace.OpenGraph(QDir(package).filePath(ROOT_GRAPH)) == true);
    workspace.SetLivePreview(false);
    workspace.show();
    QCoreApplication::processEvents();
    REQUIRE(workspace.SelectNode(ROOT_GRAPH, QStringLiteral("Default"), QStringLiteral("raster")) == true);
    RenderGraphCanvas* canvasOrNull = workspace.findChild<RenderGraphCanvas*>();
    REQUIRE(canvasOrNull != nullptr);
    QTimer::singleShot(0, &workspace, []() {
        QMenu* menuOrNull = qobject_cast<QMenu*>(QApplication::activePopupWidget());
        REQUIRE(menuOrNull != nullptr);
        QAction* openOrNull = menuOrNull->findChild<QAction*>(QStringLiteral("renderGraphOpenSubgraph"));
        REQUIRE(openOrNull != nullptr);
        CHECK(openOrNull->isEnabled() == true);
        CHECK(menuOrNull->findChild<QAction*>(QStringLiteral("renderGraphCreateSubgraphAction")) == nullptr);
        menuOrNull->close();
        openOrNull->trigger();
    });
    const QPoint position =
        canvasOrNull->mapFromScene(canvasOrNull->GetNodePosition(QStringLiteral("raster")) + QPointF(10, 10));
    QContextMenuEvent context(QContextMenuEvent::Mouse, position, canvasOrNull->viewport()->mapToGlobal(position));
    QCoreApplication::sendEvent(canvasOrNull->viewport(), &context);
    CHECK(canvasOrNull->GetFile() == LIBRARY);
    REQUIRE(workspace.SelectNode(LIBRARY, QStringLiteral("ColorAndDepth"), QStringLiteral("draw")) == true);
    CHECK(workspace.GetSelectedShaderSources() ==
          QStringList{QStringLiteral("main_shaders/geometry.slang"), QStringLiteral("main_shaders/color.slang")});
    QTreeWidget* treeOrNull = workspace.findChild<QTreeWidget*>(QStringLiteral("renderGraphTree"));
    REQUIRE(treeOrNull != nullptr);
    QTreeWidgetItem* drawOrNull = treeOrNull->currentItem();
    REQUIRE(drawOrNull != nullptr);
    // Right click the draw item while another node is selected: the menu must use the clicked item.
    REQUIRE(workspace.SelectNode(ROOT_GRAPH, QStringLiteral("Default"), QStringLiteral("scene")) == true);
    // SelectNode rebuilds the tree, so resolve the item again by identity.
    const QList<QTreeWidgetItem*> matches =
        treeOrNull->findItems(QStringLiteral("draw"), Qt::MatchExactly | Qt::MatchRecursive);
    REQUIRE(matches.isEmpty() == false);
    QTimer::singleShot(0, &workspace, []() {
        QMenu* menuOrNull = qobject_cast<QMenu*>(QApplication::activePopupWidget());
        REQUIRE(menuOrNull != nullptr);
        CHECK(menuOrNull->findChild<QAction*>(QStringLiteral("renderGraphOpenSubgraph")) == nullptr);
        QMenu* shadersOrNull = menuOrNull->findChild<QMenu*>(QStringLiteral("renderGraphViewShaders"));
        REQUIRE(shadersOrNull != nullptr);
        REQUIRE(shadersOrNull->actions().size() == 2);
        shadersOrNull->actions().at(0)->trigger();
        menuOrNull->close();
    });
    treeOrNull->scrollToItem(matches.at(0));
    Q_EMIT treeOrNull->customContextMenuRequested(treeOrNull->visualItemRect(matches.at(0)).center());
    QComboBox* sourceOrNull = workspace.findChild<QComboBox*>(QStringLiteral("renderGraphSourceFile"));
    REQUIRE(sourceOrNull != nullptr);
    CHECK(sourceOrNull->currentText() == QStringLiteral("main_shaders/geometry.slang"));
    REQUIRE(workspace.SelectNode(ROOT_GRAPH, QStringLiteral("Default"), QStringLiteral("scene")) == true);
    CHECK(workspace.GetSelectedShaderSources().isEmpty() == true);
    QTimer::singleShot(0, &workspace, []() {
        QMenu* menuOrNull = qobject_cast<QMenu*>(QApplication::activePopupWidget());
        REQUIRE(menuOrNull != nullptr);
        QAction* removeOrNull = menuOrNull->findChild<QAction*>(QStringLiteral("renderGraphRemoveNodeAction"));
        REQUIRE(removeOrNull != nullptr);
        menuOrNull->close();
        removeOrNull->trigger();
    });
    Q_EMIT treeOrNull->customContextMenuRequested(treeOrNull->visualItemRect(treeOrNull->currentItem()).center());
    CHECK(canvasOrNull->HasNode(QStringLiteral("scene")) == false);
    workspace.Undo();
    CHECK(canvasOrNull->HasNode(QStringLiteral("scene")) == true);
    REQUIRE(workspace.SelectNode(LIBRARY, QStringLiteral("DepthOnly"), QStringLiteral("draw")) == true);
    CHECK(workspace.GetSelectedShaderSources() ==
          QStringList{QStringLiteral("main_shaders/geometry.slang"), QStringLiteral("main_shaders/depth.slang")});
    const auto closeDetails = []() {
        QDialog* dialogOrNull = qobject_cast<QDialog*>(QApplication::activeModalWidget());
        if (dialogOrNull != nullptr)
        {
            dialogOrNull->accept();
        }
    };
    QTimer::singleShot(0, &workspace, closeDetails);
    REQUIRE(canvasOrNull->ActivateNode(QStringLiteral("draw")) == true);
    QTimer::singleShot(0, &workspace, closeDetails);
    Q_EMIT treeOrNull->itemDoubleClicked(treeOrNull->currentItem(), 0);
}

TEST_CASE("Subgraph references choose authored graphs and configurations from dropdowns",
          "[editor][render-graph][subgraph]")
{
    QTemporaryDir project;
    const QString package = MakePackage(project);
    RendererWorkspace workspace({});
    workspace.SetProject(project.path(), 1);
    REQUIRE(workspace.OpenGraph(QDir(package).filePath(ROOT_GRAPH)) == true);
    workspace.SetLivePreview(false);
    const QString otherFile = QStringLiteral("other.lurender.json");
    REQUIRE(workspace.GetDocument().CreateSubgraph(ROOT_GRAPH,
                                                   QStringLiteral("Default"),
                                                   QStringLiteral("other"),
                                                   QStringLiteral("other")) == RenderGraphDocumentStatus::Ok);
    QJsonArray configurations;
    configurations.append(QJsonObject{{QStringLiteral("id"), QStringLiteral("DepthOnly")},
                                      {QStringLiteral("inputs"), QJsonArray{}},
                                      {QStringLiteral("outputs"), QJsonArray{}},
                                      {QStringLiteral("nodes"), QJsonArray{}},
                                      {QStringLiteral("edges"), QJsonArray{}}});
    QJsonObject otherGraph = QJsonDocument::fromJson(workspace.GetDocument().GetDraft(otherFile)).object();
    otherGraph.insert(QStringLiteral("configurations"), configurations);
    otherGraph.insert(QStringLiteral("default"), QStringLiteral("DepthOnly"));
    REQUIRE(workspace.GetDocument().SetText(otherFile, QJsonDocument(otherGraph).toJson()) ==
            RenderGraphDocumentStatus::Ok);
    REQUIRE(workspace.SelectNode(ROOT_GRAPH, QStringLiteral("Default"), QStringLiteral("raster")) == true);

    QComboBox* assetOrNull = workspace.findChild<QComboBox*>(QStringLiteral("renderGraphField_asset"));
    REQUIRE(assetOrNull != nullptr);
    QStringList assets;
    for (int32 i = 0; i < assetOrNull->count(); ++i)
    {
        assets.append(assetOrNull->itemText(i));
    }
    // The referencing graph never offers itself.
    CHECK(assets == QStringList{otherFile, LIBRARY});
    CHECK(assetOrNull->currentText() == LIBRARY);
    QComboBox* configurationOrNull = workspace.findChild<QComboBox*>(QStringLiteral("renderGraphField_configuration"));
    REQUIRE(configurationOrNull != nullptr);
    REQUIRE(configurationOrNull->count() == 2);
    CHECK(configurationOrNull->itemText(0) == QStringLiteral("ColorAndDepth"));
    CHECK(configurationOrNull->itemText(1) == QStringLiteral("DepthOnly"));

    // Choosing another asset re-renders the inspector from inside the combo's own signal;
    // the old widgets survive until the event loop deletes them.
    const QPointer<QComboBox> oldAsset(assetOrNull);
    assetOrNull->setCurrentText(otherFile);
    Q_EMIT assetOrNull->activated(assetOrNull->currentIndex());
    QJsonObject raster =
        FindNode(workspace.GetDocument(), ROOT_GRAPH, QStringLiteral("Default"), QStringLiteral("raster"));
    CHECK(raster.value(QStringLiteral("asset")).toString() == otherFile);
    // ColorAndDepth is not authored there, so the reference follows the asset's default.
    CHECK(raster.value(QStringLiteral("configuration")).toString() == QStringLiteral("DepthOnly"));
    CHECK(oldAsset.isNull() == false);
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    CHECK(oldAsset.isNull() == true);

    // Losing focus commits a text field and re-renders the inspector from inside the field's
    // focus-out handler, which still uses the field afterwards (the reported crash).
    REQUIRE(workspace.GetDocument().AddNode(ROOT_GRAPH,
                                            QStringLiteral("Default"),
                                            QJsonObject{{QStringLiteral("id"), QStringLiteral("note")},
                                                        {QStringLiteral("kind"), QStringLiteral("Scene")},
                                                        {QStringLiteral("label"), QStringLiteral("before")}}) ==
            RenderGraphDocumentStatus::Ok);
    REQUIRE(workspace.SelectNode(ROOT_GRAPH, QStringLiteral("Default"), QStringLiteral("note")) == true);
    workspace.show();
    workspace.activateWindow();
    REQUIRE(QTest::qWaitForWindowActive(&workspace) == true);
    QLineEdit* labelOrNull = workspace.findChild<QLineEdit*>(QStringLiteral("renderGraphField_label"));
    REQUIRE(labelOrNull != nullptr);
    QTreeWidget* treeOrNull = workspace.findChild<QTreeWidget*>(QStringLiteral("renderGraphTree"));
    REQUIRE(treeOrNull != nullptr);
    const QPointer<QLineEdit> oldLabel(labelOrNull);
    labelOrNull->setFocus(Qt::OtherFocusReason);
    REQUIRE(labelOrNull->hasFocus() == true);
    labelOrNull->selectAll();
    QTest::keyClicks(labelOrNull, QStringLiteral("after"));
    treeOrNull->setFocus(Qt::OtherFocusReason);
    CHECK(FindNode(workspace.GetDocument(), ROOT_GRAPH, QStringLiteral("Default"), QStringLiteral("note"))
              .value(QStringLiteral("label"))
              .toString() == QStringLiteral("after"));
    CHECK(oldLabel.isNull() == false);
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    CHECK(oldLabel.isNull() == true);
    QLineEdit* renderedOrNull = workspace.findChild<QLineEdit*>(QStringLiteral("renderGraphField_label"));
    REQUIRE(renderedOrNull != nullptr);
    CHECK(renderedOrNull->text() == QStringLiteral("after"));
}

TEST_CASE("New subgraphs respect the package file limit", "[editor][render-graph][subgraph]")
{
    // The file limit exceeds the root configuration's node limit, so fill the package with unused
    // shader sources and leave room for exactly one more subgraph library.
    QTemporaryDir project;
    const QString package = MakePackage(project);
    RenderGraphDocument probe;
    REQUIRE(probe.Load(package, ROOT_GRAPH) == RenderGraphDocumentStatus::Ok);
    for (qsizetype index = probe.GetFiles().size(); static_cast<usize>(index) + 1 < RenderGraphDocument::MAX_FILES;
         ++index)
    {
        WriteFile(QDir(package).filePath(QStringLiteral("padding/padding_%1.slang").arg(index)),
                  QByteArrayLiteral("// Unused padding source.\n"));
    }
    RenderGraphDocument document;
    REQUIRE(document.Load(package, ROOT_GRAPH) == RenderGraphDocumentStatus::Ok);
    REQUIRE(static_cast<usize>(document.GetFiles().size()) + 1 == RenderGraphDocument::MAX_FILES);
    REQUIRE(document.CreateSubgraph(ROOT_GRAPH,
                                    QStringLiteral("Default"),
                                    QStringLiteral("Library"),
                                    QStringLiteral("Library")) == RenderGraphDocumentStatus::Ok);
    const QByteArray original = document.GetDraft(ROOT_GRAPH);
    const uint64 revision = document.GetRevision();
    CHECK(document.CreateSubgraph(ROOT_GRAPH,
                                  QStringLiteral("Default"),
                                  QStringLiteral("overflow"),
                                  QStringLiteral("Overflow")) == RenderGraphDocumentStatus::Capacity);
    CHECK(document.GetDraft(ROOT_GRAPH) == original);
    CHECK(document.GetRevision() == revision);
    CHECK(document.GetFiles().contains(QStringLiteral("Overflow.lurender.json")) == false);
}

TEST_CASE("Add Node uses the displayed file default and generates collision-free IDs",
          "[editor][render-graph][node-creation]")
{
    QTemporaryDir project;
    REQUIRE(project.isValid() == true);
    const QString package = MakePackage(project);
    QWidget host;
    RendererWorkspace workspace({});
    workspace.SetProject(project.path(), 1);
    REQUIRE(workspace.OpenGraph(QDir(package).filePath(ROOT_GRAPH)) == true);
    QPushButton* add = workspace.findChild<QPushButton*>(QStringLiteral("renderGraphAddNode"));
    QLabel* message = workspace.findChild<QLabel*>(QStringLiteral("renderGraphNodeCreationMessage"));
    QTreeWidget* tree = workspace.findChild<QTreeWidget*>(QStringLiteral("renderGraphTree"));
    REQUIRE(add != nullptr);
    REQUIRE(message != nullptr);
    REQUIRE(tree != nullptr);
    QVBoxLayout* layout = new QVBoxLayout(&host);
    QWidget* properties = workspace.TakeInspectorPanel(&host);
    properties->setFixedWidth(CREATION_PROPERTIES_WIDTH);
    layout->addWidget(properties);
    host.resize(CREATION_PROPERTIES_WIDTH, CREATION_WORKSPACE_HEIGHT);
    workspace.resize(CREATION_WORKSPACE_WIDTH, CREATION_WORKSPACE_HEIGHT);
    ApplyWorkspaceStyle(&workspace);
    ApplyWorkspaceStyle(&host);
    workspace.show();
    host.show();
    REQUIRE(QTest::qWaitForWindowExposed(&workspace) == true);
    REQUIRE(QTest::qWaitForWindowExposed(&host) == true);
    QApplication::processEvents();
    CHECK(properties->x() + properties->width() <= host.width());
    const QList<QTreeWidgetItem*> files = tree->findItems(ROOT_GRAPH, Qt::MatchExactly);
    REQUIRE(files.size() == 1);
    tree->setCurrentItem(files.front());
    CHECK(workspace.GetSelection().isEmpty() == true);
    CHECK(workspace.GetCanvas().GetConfiguration() == QStringLiteral("Default"));
    const QByteArray original = workspace.GetDocument().GetDraft(ROOT_GRAPH);
    QTest::mouseClick(add, Qt::LeftButton);
    QApplication::processEvents();
    CHECK(workspace.GetSelection() == ROOT_GRAPH + QStringLiteral("#Default/scene2"));
    CHECK(workspace.GetCanvas().HasNode(QStringLiteral("scene2")) == true);
    CHECK(workspace.GetCanvas().GetSelectedNodes() == QStringList{QStringLiteral("scene2")});
    CHECK(message->isVisible() == true);
    CHECK(message->width() > 0);
    CHECK(properties->rect().contains(add->mapTo(properties, add->rect().center())) == true);
    CHECK(message->text() == QStringLiteral("Added scene2 to main.lurender.json#Default."));
    CHECK(workspace.GetDocument().GetRevision() == 1);
    workspace.Undo();
    CHECK(workspace.GetDocument().GetDraft(ROOT_GRAPH) == original);
    CHECK(workspace.GetCanvas().HasNode(QStringLiteral("scene2")) == false);
    workspace.Redo();
    CHECK(workspace.GetCanvas().HasNode(QStringLiteral("scene2")) == true);
    // A second click needs no selection or naming work, and avoids the generated ID too.
    const float64 zoom = workspace.GetCanvas().transform().m11();
    workspace.GetCanvas().centerOn(10000, 10000);
    QTest::mouseClick(add, Qt::LeftButton);
    QApplication::processEvents();
    CHECK(workspace.GetCanvas().HasNode(QStringLiteral("scene3")) == true);
    CHECK(workspace.GetSelection() == ROOT_GRAPH + QStringLiteral("#Default/scene3"));
    CHECK(workspace.GetCanvas().transform().m11() == zoom);
    CHECK(workspace.GetCanvas().viewport()->rect().contains(workspace.GetCanvas().mapFromScene(
              workspace.GetCanvas().GetNodePosition(QStringLiteral("scene3")))) == true);
    CHECK(workspace.GetDocument().GetSaved(ROOT_GRAPH) == original);
    const QString capture = qEnvironmentVariable("LUDUS_EDITOR_ADD_NODE_CAPTURE");
    if (capture.isEmpty() == false)
    {
        REQUIRE(host.grab().save(capture) == true);
        REQUIRE(workspace.grab().save(capture + QStringLiteral("-canvas.png")) == true);
    }
}

TEST_CASE("Add Node follows library configurations and avoids IDs belonging to other node types",
          "[editor][render-graph][node-creation]")
{
    QTemporaryDir project;
    const QString package = MakePackage(project);
    RendererWorkspace workspace({});
    workspace.SetProject(project.path(), 1);
    REQUIRE(workspace.OpenGraph(QDir(package).filePath(ROOT_GRAPH)) == true);
    const QByteArray rootBefore = workspace.GetDocument().GetDraft(ROOT_GRAPH);
    const QString configuration = QStringLiteral("DepthOnly");
    REQUIRE(workspace.SelectNode(LIBRARY, configuration, {}) == true);
    REQUIRE(workspace.GetDocument().AddNode(LIBRARY,
                                            configuration,
                                            QJsonObject{{QStringLiteral("id"), QStringLiteral("graphicspipeline")},
                                                        {QStringLiteral("kind"), QStringLiteral("Scene")}}) ==
            RenderGraphDocumentStatus::Ok);
    QPushButton* add = workspace.findChild<QPushButton*>(QStringLiteral("renderGraphAddNode"));
    REQUIRE(add != nullptr);
    QComboBox* kind = workspace.findChild<QComboBox*>(QStringLiteral("renderGraphNewKind"));
    REQUIRE(kind != nullptr);
    kind->setCurrentText(QStringLiteral("GraphicsPipeline"));
    add->click();
    CHECK(FindNode(workspace.GetDocument(), LIBRARY, configuration, QStringLiteral("graphicspipeline2"))
              .value(QStringLiteral("kind")) == QStringLiteral("GraphicsPipeline"));
    CHECK(
        FindNode(workspace.GetDocument(), LIBRARY, QStringLiteral("ColorAndDepth"), QStringLiteral("graphicspipeline2"))
            .isEmpty() == true);
    CHECK(workspace.GetDocument().GetDraft(ROOT_GRAPH) == rootBefore);
    CHECK(workspace.GetSelection() == LIBRARY + QStringLiteral("#DepthOnly/graphicspipeline2"));
}

TEST_CASE("Add Node explains when no graph is open", "[editor][render-graph][node-creation]")
{
    RendererWorkspace workspace({});
    QPushButton* add = workspace.findChild<QPushButton*>(QStringLiteral("renderGraphAddNode"));
    QLabel* message = workspace.findChild<QLabel*>(QStringLiteral("renderGraphNodeCreationMessage"));
    REQUIRE(add != nullptr);
    REQUIRE(message != nullptr);
    add->click();
    CHECK(message->text() == QStringLiteral("Cannot add a node: open or create a render graph first."));
    CHECK(message->isHidden() == false);
    CHECK(workspace.GetStatusText() == message->text());
    CHECK(workspace.GetDocument().CanUndo() == false);
}

TEST_CASE("Add Node explains rejected drafts without changing their content or history",
          "[editor][render-graph][node-creation]")
{
    QTemporaryDir project;
    const QString package = MakePackage(project);
    RendererWorkspace workspace({});
    workspace.SetProject(project.path(), 1);
    REQUIRE(workspace.OpenGraph(QDir(package).filePath(ROOT_GRAPH)) == true);
    QJsonObject graph;
    REQUIRE(workspace.GetDocument().GetGraph(ROOT_GRAPH, graph) == true);
    QString expected;
    QByteArray bytes;
    SECTION("malformed graph")
    {
        bytes = QByteArrayLiteral("{");
        expected = QStringLiteral("not a valid graph JSON object");
    }
    SECTION("invalid default configuration")
    {
        graph.insert(QStringLiteral("default"), QStringLiteral("Missing"));
        bytes = EncodeCanonicalJson(graph);
        expected = QStringLiteral("Fix its default or configurations in Source");
    }
    SECTION("missing nodes array")
    {
        QJsonArray configurations = graph.value(QStringLiteral("configurations")).toArray();
        QJsonObject configuration = configurations.at(0).toObject();
        configuration.remove(QStringLiteral("nodes"));
        configurations.replace(0, configuration);
        graph.insert(QStringLiteral("configurations"), configurations);
        bytes = EncodeCanonicalJson(graph);
        expected = QStringLiteral("must contain a nodes array");
    }
    SECTION("source capacity")
    {
        graph.insert(QStringLiteral("padding"), QString());
        const qsizetype padding = RenderGraphDocument::MAX_FILE_BYTES - EncodeCanonicalJson(graph).size();
        graph.insert(QStringLiteral("padding"), QString(padding, QLatin1Char('x')));
        bytes = EncodeCanonicalJson(graph);
        REQUIRE(bytes.size() == RenderGraphDocument::MAX_FILE_BYTES);
        constexpr qsizetype KIBIBYTE = 1024;
        expected = QStringLiteral("exceeds the render-graph source limits: %1 files, %2 KiB per file")
                       .arg(RenderGraphDocument::MAX_FILES)
                       .arg(RenderGraphDocument::MAX_FILE_BYTES / KIBIBYTE);
    }
    REQUIRE(workspace.GetDocument().SetText(ROOT_GRAPH, bytes) == RenderGraphDocumentStatus::Ok);
    static_cast<void>(workspace.SelectNode(ROOT_GRAPH, {}, {}));
    const uint64 revision = workspace.GetDocument().GetRevision();
    QPushButton* add = workspace.findChild<QPushButton*>(QStringLiteral("renderGraphAddNode"));
    QLabel* message = workspace.findChild<QLabel*>(QStringLiteral("renderGraphNodeCreationMessage"));
    REQUIRE(add != nullptr);
    REQUIRE(message != nullptr);
    add->click();
    CHECK(message->text().startsWith(QStringLiteral("Cannot add")) == true);
    CHECK(message->text().contains(expected) == true);
    CHECK(message->isHidden() == false);
    CHECK(workspace.GetStatusText() == message->text());
    CHECK(workspace.GetDocument().GetDraft(ROOT_GRAPH) == bytes);
    CHECK(workspace.GetDocument().GetRevision() == revision);
}

TEST_CASE("Shader source exposes draft input fields and named outputs", "[editor][render-graph][source-editor]")
{
    QTemporaryDir project;
    const QString package = MakePackage(project);
    RendererWorkspace workspace({});
    workspace.SetProject(project.path(), 1);
    REQUIRE(workspace.OpenGraph(QDir(package).filePath(ROOT_GRAPH)) == true);
    QComboBox* selectorOrNull = workspace.findChild<QComboBox*>(QStringLiteral("renderGraphSourceFile"));
    QPlainTextEdit* interfaceOrNull =
        workspace.findChild<QPlainTextEdit*>(QStringLiteral("renderGraphSourceInterface"));
    QPlainTextEdit* sourceOrNull = workspace.findChild<QPlainTextEdit*>(QStringLiteral("renderGraphSource"));
    REQUIRE(selectorOrNull != nullptr);
    REQUIRE(interfaceOrNull != nullptr);
    REQUIRE(sourceOrNull != nullptr);
    selectorOrNull->setCurrentText(QStringLiteral("main_shaders/color.slang"));
    CHECK(interfaceOrNull->isReadOnly() == true);
    CHECK(interfaceOrNull->toPlainText().contains(QStringLiteral("PSMain (fragment)")) == true);
    CHECK(interfaceOrNull->toPlainText().contains(QStringLiteral("PositionClip : Float4  [SV_Position, built-in]")) ==
          true);
    CHECK(interfaceOrNull->toPlainText().contains(QStringLiteral("Color : Float4  [COLOR0, location 0]")) == true);
    CHECK(interfaceOrNull->toPlainText().contains(QStringLiteral("Color : float4 → SV_Target0")) == true);
    CHECK(sourceOrNull->toPlainText().toUtf8() == workspace.GetDocument().GetDraft(selectorOrNull->currentText()));
    CHECK(workspace.IsDirty() == false);
    const QString capture = qEnvironmentVariable("LUDUS_EDITOR_SHADER_INTERFACE_CAPTURE");
    if (capture.isEmpty() == false)
    {
        ApplyWorkspaceStyle(&workspace);
        workspace.resize(CREATION_WORKSPACE_WIDTH, CREATION_WORKSPACE_HEIGHT);
        QTabWidget* tabsOrNull = workspace.findChild<QTabWidget*>(QStringLiteral("renderGraphViews"));
        REQUIRE(tabsOrNull != nullptr);
        tabsOrNull->setCurrentIndex(1);
        workspace.show();
        QApplication::processEvents();
        REQUIRE(workspace.grab().save(capture) == true);
    }

    selectorOrNull->setCurrentText(QStringLiteral("main_shaders/geometry.slang"));
    CHECK(interfaceOrNull->toPlainText().contains(QStringLiteral("PositionMesh : Float3")) == true);
    CHECK(interfaceOrNull->toPlainText().contains(QStringLiteral("Outputs\nRasterVarying")) == true);
    selectorOrNull->setCurrentText(QStringLiteral("main_shaders/depth.slang"));
    CHECK(interfaceOrNull->toPlainText().contains(QStringLiteral("fixed-function depth")) == true);
    CHECK(interfaceOrNull->toPlainText().contains(QStringLiteral("returns void")) == true);
    CHECK(interfaceOrNull->toPlainText().contains(QStringLiteral("SV_Target0")) == false);

    const QString manifestFile = QStringLiteral("main.lushader.json");
    selectorOrNull->setCurrentText(manifestFile);
    CHECK(interfaceOrNull->parentWidget()->isHidden() == true);
    sourceOrNull->setPlainText(QStringLiteral("{ broken manifest"));
    selectorOrNull->setCurrentText(QStringLiteral("main_shaders/color.slang"));
    CHECK(interfaceOrNull->toPlainText().contains(QStringLiteral("missing or invalid")) == true);
    workspace.Undo();
    CHECK(selectorOrNull->currentText() == manifestFile);
    selectorOrNull->setCurrentText(QStringLiteral("main_shaders/color.slang"));
    CHECK(interfaceOrNull->toPlainText().contains(QStringLiteral("Color : float4 → SV_Target0")) == true);
}

#if !defined(Q_OS_WASM)
TEST_CASE("Graph Save formats edited shaders as one undoable package revision",
          "[editor][render-graph][automatic-format]")
{
    if (CodeFormatter::IsAvailable() == false || FindShaderFormatter().isEmpty() == true)
    {
        SKIP("Pinned native clang-format is unavailable");
    }
    QTemporaryDir project;
    const QString package = MakePackage(project);
    const ToolingPaths tooling{FindPython(), {}, QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT)};
    RendererWorkspace workspace(tooling);
    workspace.SetProject(project.path(), 1);
    REQUIRE(workspace.OpenGraph(QDir(package).filePath(ROOT_GRAPH)) == true);
    QComboBox* selectorOrNull = workspace.findChild<QComboBox*>(QStringLiteral("renderGraphSourceFile"));
    CodeEditor* sourceOrNull = workspace.findChild<CodeEditor*>(QStringLiteral("renderGraphSource"));
    REQUIRE(selectorOrNull != nullptr);
    REQUIRE(sourceOrNull != nullptr);
    const QStringList files{QStringLiteral("main_shaders/color.slang"), QStringLiteral("main_shaders/depth.slang")};
    const QString draft = QStringLiteral("float Half(float value){return value*0.5;}\n");
    // Each file starts a formatter process, which takes over a second on a sanitizer runner.
    workspace.SetShaderSaveTimeout(JOB_TIMEOUT_MILLISECONDS);
    for (const QString& file : files)
    {
        selectorOrNull->setCurrentText(file);
        sourceOrNull->setPlainText(draft);
    }
    QSettings settings;
    const QString key = QStringLiteral("codeEditor/slang/formatOnSave");
    settings.setValue(key, true);
    const bool isSaved = workspace.Save();
    settings.remove(key);
    REQUIRE(isSaved == true);
    const QLabel* statusOrNull = workspace.findChild<QLabel*>(QStringLiteral("renderGraphStatus"));
    REQUIRE(statusOrNull != nullptr);
    INFO(statusOrNull->text().toStdString());
    for (const QString& file : files)
    {
        CHECK(ReadFile(QDir(package).filePath(file)).contains("return value * 0.5;") == true);
    }
    workspace.Undo();
    for (const QString& file : files)
    {
        CHECK(workspace.GetDocument().GetDraft(file) == draft.toUtf8());
    }
}

TEST_CASE("Format Document runs the shared Slang adapter with the project's shader style",
          "[editor][render-graph][source-editor][format]")
{
    if (CodeFormatter::IsAvailable() == false || FindShaderFormatter().isEmpty() == true)
    {
        SKIP("Pinned native clang-format is unavailable");
    }
    QTemporaryDir project;
    const QString package = MakePackage(project);
    WriteFile(QDir(project.path()).filePath(QStringLiteral(".lusl-format")), QByteArrayLiteral("IndentWidth: 2\n"));
    const ToolingPaths tooling{FindPython(), {}, QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT)};
    RendererWorkspace workspace(tooling);
    workspace.SetProject(project.path(), 1);
    REQUIRE(workspace.OpenGraph(QDir(package).filePath(ROOT_GRAPH)) == true);
    QComboBox* selectorOrNull = workspace.findChild<QComboBox*>(QStringLiteral("renderGraphSourceFile"));
    CodeEditor* sourceOrNull = workspace.findChild<CodeEditor*>(QStringLiteral("renderGraphSource"));
    REQUIRE(selectorOrNull != nullptr);
    REQUIRE(sourceOrNull != nullptr);
    selectorOrNull->setCurrentText(QStringLiteral("main_shaders/color.slang"));
    QAction* formatOrNull = sourceOrNull->findChild<QAction*>(QStringLiteral("codeEditorFormat"));
    REQUIRE(formatOrNull != nullptr);
    CHECK(formatOrNull->isEnabled() == true);
    const QString draft = QStringLiteral("[noinline] float Half(float value){return value*0.5;}\n");
    const QString formatted = QStringLiteral("[noinline] float Half(float value)\n{\n  return value * 0.5;\n}\n");
    sourceOrNull->setPlainText(draft);
    formatOrNull->trigger();
    REQUIRE(QTest::qWaitFor([sourceOrNull, &formatted]() { return sourceOrNull->toPlainText() == formatted; },
                            JOB_TIMEOUT_MILLISECONDS) == true);
    workspace.Undo();
    CHECK(sourceOrNull->toPlainText() == draft);
}
#endif

TEST_CASE("Shader interface lists shared-source programs and uniform fields", "[editor][render-graph][source-editor]")
{
    const QByteArray manifest = R"json({
      "schemas":[{"id":"Varying","fields":[{"id":"Color","type":"Float4","semantic":"COLOR0","location":0}]},
                 {"id":"Material","role":"Uniform","fields":[{"id":"Tint","type":"Float4"}]}],
      "programs":[{"id":"Tinted","function":"Shade","stage":"fragment","source":"shaders/color.slang",
                   "input":"Varying","output":"Color","bindings":[{"id":"material","schema":"Material","slot":2}]},
                  {"id":"Coverage","function":"Coverage","stage":"fragment","source":"shaders/color.slang",
                   "input":"Varying","output":"Depth","bindings":[]}]
    })json";
    const QString description = DescribeShaderInterface(manifest, QStringLiteral("shaders/./color.slang"));
    CHECK(description.contains(QStringLiteral("Tinted — Shade (fragment)")) == true);
    CHECK(description.contains(QStringLiteral("Coverage — Coverage (fragment)")) == true);
    CHECK(description.contains(QStringLiteral("material — slot 2, set 0")) == true);
    CHECK(description.contains(QStringLiteral("Tint : Float4")) == true);
    CHECK(DescribeShaderInterface(manifest, QStringLiteral("other.slang"))
              .contains(QStringLiteral("No shader program")) == true);
    CHECK(DescribeShaderInterface(QByteArrayLiteral("[]"), QStringLiteral("color.slang"))
              .contains(QStringLiteral("unavailable")) == true);
}

TEST_CASE("Destroying the Properties window under a focused field keeps the graph as authored",
          "[editor][render-graph][properties-teardown]")
{
    const QString field = GENERATE(QStringLiteral("renderGraphLayoutX"), QStringLiteral("renderGraphLayoutY"));
    const bool shouldEdit = GENERATE(false, true);
    INFO(field.toStdString() << (shouldEdit == true ? " edited" : " only focused"));
    QTemporaryDir project;
    const QString package = MakePackage(project);
    RendererWorkspace workspace({});
    workspace.SetProject(project.path(), 1);
    REQUIRE(workspace.OpenGraph(QDir(package).filePath(ROOT_GRAPH)) == true);
    REQUIRE(workspace.SelectNode(ROOT_GRAPH, QStringLiteral("Default"), QStringLiteral("raster")) == true);
    // The node stores no position, so committing the shown 0, 0 would add one.
    REQUIRE(GetStoredPositions(workspace.GetDocument()).isEmpty() == true);
    const uint64 revision = workspace.GetDocument().GetRevision();
    {
        QWidget host;
        HostPropertiesPanel(workspace, host);
        QSpinBox* coordinateOrNull = host.findChild<QSpinBox*>(field);
        REQUIRE(coordinateOrNull != nullptr);
        coordinateOrNull->setFocus(Qt::OtherFocusReason);
        REQUIRE(coordinateOrNull->hasFocus() == true);
        if (shouldEdit == true)
        {
            coordinateOrNull->selectAll();
            QTest::keyClicks(coordinateOrNull, QStringLiteral("7"));
        }
        // The spin box commits on focus loss, so the document changes only while the host is destroyed.
        REQUIRE(workspace.GetDocument().GetRevision() == revision);
    }
    // The panel died with its host; only the document may be read from here on.
    if (shouldEdit == false)
    {
        CHECK(workspace.GetDocument().GetRevision() == revision);
        CHECK(workspace.GetDocument().IsDirty() == false);
        CHECK(workspace.GetDocument().CanUndo() == false);
        return;
    }
    const bool isX = field == QStringLiteral("renderGraphLayoutX");
    const QJsonArray positions = GetStoredPositions(workspace.GetDocument());
    REQUIRE(positions.size() == 1);
    CHECK(positions.at(0).toObject() == QJsonObject{{QStringLiteral("node"), QStringLiteral("raster")},
                                                    {QStringLiteral("x"), isX == true ? 7 : 0},
                                                    {QStringLiteral("y"), isX == true ? 0 : 7}});
    CHECK(workspace.GetDocument().IsDirty() == true);
}

TEST_CASE("Destroying the Properties window keeps a pending pipeline edit",
          "[editor][render-graph][pipeline][properties-teardown]")
{
    QTemporaryDir project;
    const QString package = MakePackage(project, QStringLiteral("compute_mixed"));
    RendererWorkspace workspace({});
    workspace.SetProject(project.path(), 1);
    REQUIRE(workspace.OpenGraph(QDir(package).filePath(ROOT_GRAPH)) == true);
    workspace.SetLivePreview(false);
    REQUIRE(workspace.SelectNode(ROOT_GRAPH, QStringLiteral("Default"), QStringLiteral("shade")) == true);
    const auto getTraversalSource = [&workspace]() {
        return FindNode(workspace.GetDocument(), ROOT_GRAPH, QStringLiteral("Default"), QStringLiteral("shade"))
            .value(QStringLiteral("invocation"))
            .toObject()
            .value(QStringLiteral("traversal_source"))
            .toString();
    };
    const QString source = QStringLiteral("main_shaders/shade.slang");
    {
        QWidget host;
        HostPropertiesPanel(workspace, host);
        QComboBox* traversalOrNull = host.findChild<QComboBox*>(QStringLiteral("renderGraphTraversal"));
        REQUIRE(traversalOrNull != nullptr);
        traversalOrNull->setCurrentIndex(traversalOrNull->findData(QStringLiteral("Custom")));
        QTabWidget* partsOrNull = host.findChild<QTabWidget*>(QStringLiteral("renderGraphPipelineParts"));
        QLineEdit* sourceOrNull = host.findChild<QLineEdit*>(QStringLiteral("renderGraphTraversalSource"));
        REQUIRE(partsOrNull != nullptr);
        REQUIRE(sourceOrNull != nullptr);
        for (int32 part = 0; part < partsOrNull->count(); ++part)
        {
            if (partsOrNull->widget(part)->isAncestorOf(sourceOrNull) == true)
            {
                partsOrNull->setCurrentIndex(part);
            }
        }
        sourceOrNull->setFocus(Qt::OtherFocusReason);
        REQUIRE(sourceOrNull->hasFocus() == true);
        QTest::keyClicks(sourceOrNull, source);
        REQUIRE(getTraversalSource() != source);
    }
    // Applying the edit also refreshes the assigned shaders shown in the pipeline editor.
    CHECK(getTraversalSource() == source);
}

TEST_CASE("Destroying the visible main window recovers the pending Properties edit",
          "[editor][render-graph][properties-teardown]")
{
    // The event loop can return without closing the window, which then destroys itself while it is still visible.
    QTemporaryDir project;
    QTemporaryDir settings;
    const QString package = MakePackage(project);
    EditorController controller({});
    QPointer<RendererWorkspace> workspaceOrNull;
    {
        MainWindow window(&controller, nullptr, QDir(settings.path()).filePath(QStringLiteral("layout.ini")));
        workspaceOrNull = window.findChild<RendererWorkspace*>(QStringLiteral("rendererWorkspace"));
        REQUIRE(workspaceOrNull.isNull() == false);
        window.show();
        workspaceOrNull->SetProject(project.path(), 1);
        REQUIRE(workspaceOrNull->OpenGraph(QDir(package).filePath(ROOT_GRAPH)) == true);
        REQUIRE(workspaceOrNull->SelectNode(ROOT_GRAPH, QStringLiteral("Default"), QStringLiteral("raster")) == true);
        QDockWidget* dockOrNull = window.findChild<QDockWidget*>(QStringLiteral("propertiesDock"));
        QStackedWidget* stackOrNull = window.findChild<QStackedWidget*>(QStringLiteral("propertiesStack"));
        QWidget* panelOrNull = window.findChild<QWidget*>(QStringLiteral("renderGraphProperties"));
        QSpinBox* coordinateOrNull = window.findChild<QSpinBox*>(QStringLiteral("renderGraphLayoutX"));
        REQUIRE(dockOrNull != nullptr);
        REQUIRE(stackOrNull != nullptr);
        REQUIRE(panelOrNull != nullptr);
        REQUIRE(coordinateOrNull != nullptr);
        dockOrNull->show();
        dockOrNull->raise();
        QCoreApplication::processEvents();
        stackOrNull->setCurrentWidget(panelOrNull);
        window.activateWindow();
        REQUIRE(QTest::qWaitForWindowActive(&window) == true);
        coordinateOrNull->setFocus(Qt::OtherFocusReason);
        REQUIRE(coordinateOrNull->hasFocus() == true);
        coordinateOrNull->selectAll();
        QTest::keyClicks(coordinateOrNull, QStringLiteral("7"));
    }
    CHECK(workspaceOrNull.isNull() == true);
    // Nothing asked to save or discard the edit, so the next session must be able to recover it.
    RenderGraphDocument reopened;
    REQUIRE(reopened.Load(package, ROOT_GRAPH) == RenderGraphDocumentStatus::Ok);
    const RenderGraphRecoveryStore store(qEnvironmentVariable("LUDUS_EDITOR_RECOVERY_DIRECTORY"));
    const QStringList checkpoints = store.Find(reopened);
    REQUIRE(checkpoints.size() == 1);
    RenderGraphRecoveryCheckpoint checkpoint;
    QString error;
    REQUIRE(store.Read(checkpoints.constFirst(), reopened, checkpoint, error) == true);
    REQUIRE(reopened.RestoreRecoverySnapshot(checkpoint.Draft, checkpoint.SavedHashes, checkpoint.IsBuiltIn) ==
            RenderGraphDocumentStatus::Ok);
    const QJsonArray positions = GetStoredPositions(reopened);
    REQUIRE(positions.size() == 1);
    CHECK(positions.at(0).toObject().value(QStringLiteral("x")).toInt() == 7);
}

TEST_CASE("Destroying a workspace window under a focused field does not crash",
          "[editor][render-graph][properties-teardown]")
{
    QTemporaryDir project;
    const QString package = MakePackage(project);
    uint32 changes = 0;
    bool hasFocusedField = false;
    {
        RendererWorkspace workspace({});
        workspace.SetProject(project.path(), 1);
        REQUIRE(workspace.OpenGraph(QDir(package).filePath(ROOT_GRAPH)) == true);
        REQUIRE(workspace.SelectNode(ROOT_GRAPH, QStringLiteral("Default"), QStringLiteral("raster")) == true);
        workspace.show();
        workspace.activateWindow();
        REQUIRE(QTest::qWaitForWindowActive(&workspace) == true);
        QSpinBox* coordinateOrNull = workspace.findChild<QSpinBox*>(QStringLiteral("renderGraphLayoutX"));
        REQUIRE(coordinateOrNull != nullptr);
        coordinateOrNull->setFocus(Qt::OtherFocusReason);
        hasFocusedField = coordinateOrNull->hasFocus();
        coordinateOrNull->selectAll();
        QTest::keyClicks(coordinateOrNull, QStringLiteral("7"));
        QObject::connect(&workspace, &RendererWorkspace::DocumentChanged, &workspace, [&changes]() { ++changes; });
    }
    REQUIRE(hasFocusedField == true);
    // The commit ran while the workspace was still whole.
    CHECK(changes > 0);
}

namespace
{
constexpr int32 CLOSE_WINDOW_WIDTH = 1440;
constexpr int32 CLOSE_WINDOW_HEIGHT = 900;
constexpr int32 PROMPT_POLL_MILLISECONDS = 10;
constexpr int32 CLOSE_WAIT_MILLISECONDS = 20000;
constexpr int32 TYPED_COORDINATE = 7;
constexpr float64 LONG_EXPOSURE = 1.2345;
constexpr float64 LONG_SETTING = 0.12345678;

/// Answers each unsaved render graph prompt while in scope. Any other modal dialog is cancelled, so an unexpected one
/// fails the case instead of blocking it.
class UnsavedGraphPrompt final
{
public:
    explicit UnsavedGraphPrompt(QMessageBox::StandardButton answer)
    {
        QObject::connect(&mPoll, &QTimer::timeout, &mPoll, [this, answer]() {
            QDialog* dialogOrNull = qobject_cast<QDialog*>(QApplication::activeModalWidget());
            QMessageBox* boxOrNull = qobject_cast<QMessageBox*>(dialogOrNull);
            // macOS ignores a message box's window title, so match the question.
            if (boxOrNull != nullptr &&
                boxOrNull->text() == QStringLiteral("Save the render-graph draft before continuing?"))
            {
                ++mCount;
                // The prompt reports the clicked button, so done() would always read as Cancel.
                boxOrNull->button(answer)->click();
            }
            else if (dialogOrNull != nullptr)
            {
                mOthers.append(boxOrNull != nullptr ? boxOrNull->text() : dialogOrNull->windowTitle());
                dialogOrNull->reject();
            }
        });
        mPoll.start(PROMPT_POLL_MILLISECONDS);
    }
    [[nodiscard]] int32 GetCount() const noexcept
    {
        return mCount;
    }
    /// Titles, or message box questions, of the other dialogs this cancelled.
    [[nodiscard]] QStringList GetOthers() const
    {
        return mOthers;
    }

private:
    QTimer mPoll;
    QStringList mOthers;
    int32 mCount = 0;
};

/// A main window with a saved graph whose selected node has no layout position, and Properties showing that node.
class OpenGraphWindow final
{
public:
    OpenGraphWindow()
        : mController({}, nullptr, mSettings.filePath(QStringLiteral("recent.json"))),
          mWindow(&mController, nullptr, mSettings.filePath(QStringLiteral("workspace.json")))
    {
        mPackage = MakePackage(mProject);
        const QString descriptor = mProject.filePath(QStringLiteral("ludus.project.json"));
        WriteFile(descriptor, QByteArrayLiteral(R"json({"version":1,"name":"Game","provider":"cmake",
"source_dir":".","preset":"linux-clang-development","target":"app","run":{"cwd":".","args":[]}})json"));
        mWindow.resize(CLOSE_WINDOW_WIDTH, CLOSE_WINDOW_HEIGHT);
        mWindow.show();
        mController.OpenProject(descriptor);
        RendererWorkspace& renderer = GetRenderer();
        renderer.SetLivePreview(false);
        DocumentWell* wellOrNull = mWindow.findChild<DocumentWell*>();
        REQUIRE(wellOrNull != nullptr);
        REQUIRE(wellOrNull->OpenDocument(&renderer) == true);
        REQUIRE(renderer.OpenGraph(QDir(mPackage).filePath(ROOT_GRAPH)) == true);
        REQUIRE(renderer.SelectNode(ROOT_GRAPH, QStringLiteral("Default"), QStringLiteral("raster")) == true);
        REQUIRE(renderer.IsDirty() == false);
    }
    [[nodiscard]] MainWindow& GetWindow() noexcept
    {
        return mWindow;
    }
    [[nodiscard]] RendererWorkspace& GetRenderer() const
    {
        RendererWorkspace* rendererOrNull = mWindow.findChild<RendererWorkspace*>();
        REQUIRE(rendererOrNull != nullptr);
        return *rendererOrNull;
    }
    [[nodiscard]] QString GetGraphPath() const
    {
        return QDir(mPackage).filePath(ROOT_GRAPH);
    }
    /// Close the window and wait until it is gone. Opening the project starts a background catalog refresh, and an
    /// accepted close() returns false and retries until that job retires.
    [[nodiscard]] bool Close()
    {
        return mWindow.close() == true ||
               QTest::qWaitFor([this]() { return mWindow.isVisible() == false; }, CLOSE_WAIT_MILLISECONDS) == true;
    }
    /// Dock or float Properties and focus the selected node's layout x, as a click in the field does.
    [[nodiscard]] QSpinBox& FocusLayoutX(bool isFloating)
    {
        QDockWidget* dockOrNull = mWindow.findChild<QDockWidget*>(QStringLiteral("propertiesDock"));
        REQUIRE(dockOrNull != nullptr);
        dockOrNull->setFloating(isFloating);
        dockOrNull->show();
        dockOrNull->raise();
        QSpinBox* layoutOrNull = mWindow.findChild<QSpinBox*>(QStringLiteral("renderGraphLayoutX"));
        REQUIRE(layoutOrNull != nullptr);
        tests::SettleFocus(*layoutOrNull);
        REQUIRE(layoutOrNull->isVisible() == true);
        REQUIRE((layoutOrNull->window() == dockOrNull) == isFloating);
        return *layoutOrNull;
    }
    /// Type a layout x that stays uncommitted: the field keeps focus and the draft is still clean.
    void TypeLayoutX(bool isFloating)
    {
        QSpinBox& layout = FocusLayoutX(isFloating);
        layout.selectAll();
        QTest::keyClicks(&layout, QString::number(TYPED_COORDINATE));
        REQUIRE(layout.hasFocus() == true);
        REQUIRE(GetRenderer().IsDirty() == false);
    }

private:
    QTemporaryDir mProject;
    QTemporaryDir mSettings;
    QString mPackage;
    EditorController mController;
    MainWindow mWindow;
};

/// The authored layout of the root graph's default configuration.
QJsonArray ReadPositions(const QByteArray& graph)
{
    const QJsonArray configurations =
        QJsonDocument::fromJson(graph).object().value(QStringLiteral("configurations")).toArray();
    REQUIRE(configurations.isEmpty() == false);
    return configurations.at(0)
        .toObject()
        .value(QStringLiteral("layout"))
        .toObject()
        .value(QStringLiteral("positions"))
        .toArray();
}

const QJsonArray TYPED_POSITIONS{QJsonObject{{QStringLiteral("node"), QStringLiteral("raster")},
                                             {QStringLiteral("x"), TYPED_COORDINATE},
                                             {QStringLiteral("y"), 0}}};
} // namespace

TEST_CASE("Closing the editor asks about a typed Properties value that still has focus",
          "[editor][render-graph][unsaved-changes]")
{
    const bool isFloating = GENERATE(false, true);
    CAPTURE(isFloating);
    OpenGraphWindow editor;
    const QByteArray saved = ReadFile(editor.GetGraphPath());
    editor.TypeLayoutX(isFloating);

    SECTION("Cancel keeps the window and the typed value")
    {
        const UnsavedGraphPrompt prompt(QMessageBox::Cancel);
        CHECK(editor.GetWindow().close() == false);
        CHECK(prompt.GetCount() == 1);
        CHECK(prompt.GetOthers().isEmpty() == true);
        CHECK(editor.GetWindow().isVisible() == true);
        CHECK(editor.GetRenderer().IsDirty() == true);
        CHECK(ReadPositions(editor.GetRenderer().GetDocument().GetDraft(ROOT_GRAPH)) == TYPED_POSITIONS);
        CHECK(ReadFile(editor.GetGraphPath()) == saved);
    }
    SECTION("Save writes the typed value")
    {
        const UnsavedGraphPrompt prompt(QMessageBox::Save);
        CHECK(editor.Close() == true);
        CHECK(prompt.GetCount() == 1);
        CHECK(prompt.GetOthers().isEmpty() == true);
        CHECK(editor.GetRenderer().IsDirty() == false);
        CHECK(ReadPositions(ReadFile(editor.GetGraphPath())) == TYPED_POSITIONS);
    }
    SECTION("Discard closes and writes nothing")
    {
        const UnsavedGraphPrompt prompt(QMessageBox::Discard);
        CHECK(editor.Close() == true);
        CHECK(prompt.GetCount() == 1);
        CHECK(prompt.GetOthers().isEmpty() == true);
        CHECK(ReadFile(editor.GetGraphPath()) == saved);
    }
}

TEST_CASE("Closing the editor ignores a focused Properties field nobody edited",
          "[editor][render-graph][unsaved-changes]")
{
    const bool isFloating = GENERATE(false, true);
    CAPTURE(isFloating);
    OpenGraphWindow editor;
    static_cast<void>(editor.FocusLayoutX(isFloating));
    const UnsavedGraphPrompt prompt(QMessageBox::Cancel);
    CHECK(editor.Close() == true);
    CHECK(prompt.GetCount() == 0);
    CHECK(prompt.GetOthers().isEmpty() == true);
    // Hiding the window takes the focus; that must not edit the draft either.
    QCoreApplication::processEvents();
    CHECK(editor.GetRenderer().IsDirty() == false);
    CHECK(editor.GetRenderer().GetDocument().GetRevision() == 0);
}

TEST_CASE("Destroying the editor with a focused Properties field publishes no document change",
          "[editor][render-graph][unsaved-changes]")
{
    const bool isFloating = GENERATE(false, true);
    CAPTURE(isFloating);
    int32 changes = 0;
    {
        OpenGraphWindow editor;
        static_cast<void>(editor.FocusLayoutX(isFloating));
        QObject::connect(&editor.GetRenderer(), &RendererWorkspace::DocumentChanged, [&changes]() { ++changes; });
    }
    // Destroying the dock moves the focus. By then the graph bindings that a change reads may be gone.
    CHECK(changes == 0);
}

TEST_CASE("Replacing the open graph or project asks about a typed Properties value",
          "[editor][render-graph][unsaved-changes]")
{
    const bool isFloating = GENERATE(false, true);
    CAPTURE(isFloating);
    OpenGraphWindow editor;
    editor.TypeLayoutX(isFloating);
    const UnsavedGraphPrompt prompt(QMessageBox::Cancel);
    SECTION("Open Render Graph")
    {
        CHECK(editor.GetRenderer().PromptOpenGraph() == false);
    }
    SECTION("New Render Graph")
    {
        CHECK(editor.GetRenderer().PromptNewGraph() == false);
    }
    SECTION("Close Project")
    {
        QAction* closeOrNull = editor.GetWindow().findChild<QAction*>(QStringLiteral("closeProjectAction"));
        REQUIRE(closeOrNull != nullptr);
        REQUIRE(closeOrNull->isEnabled() == true);
        closeOrNull->trigger();
    }
    CHECK(prompt.GetCount() == 1);
    CHECK(prompt.GetOthers().isEmpty() == true);
    CHECK(editor.GetRenderer().GetDocument().IsLoaded() == true);
    CHECK(ReadPositions(editor.GetRenderer().GetDocument().GetDraft(ROOT_GRAPH)) == TYPED_POSITIONS);
}

TEST_CASE("A discarded Properties value leaves no recovery checkpoint and an untouched field creates none",
          "[editor][render-graph][unsaved-changes][source-recovery]")
{
    const bool isTyped = GENERATE(false, true);
    CAPTURE(isTyped);
    QTemporaryDir project;
    const QString package = MakePackage(project);
    {
        QWidget properties;
        QVBoxLayout* layout = new QVBoxLayout(&properties);
        RendererWorkspace workspace({});
        layout->addWidget(workspace.TakeInspectorPanel(&properties));
        workspace.SetProject(project.path(), 1);
        REQUIRE(workspace.OpenGraph(QDir(package).filePath(ROOT_GRAPH)) == true);
        REQUIRE(workspace.SelectNode(ROOT_GRAPH, QStringLiteral("Default"), QStringLiteral("raster")) == true);
        workspace.show();
        properties.show();
        QSpinBox* layoutOrNull = properties.findChild<QSpinBox*>(QStringLiteral("renderGraphLayoutX"));
        REQUIRE(layoutOrNull != nullptr);
        tests::SettleFocus(*layoutOrNull);
        if (isTyped == true)
        {
            layoutOrNull->selectAll();
            QTest::keyClicks(layoutOrNull, QString::number(TYPED_COORDINATE));
        }
        const UnsavedGraphPrompt prompt(QMessageBox::Discard);
        CHECK(workspace.ConfirmDiscard() == true);
        CHECK(prompt.GetCount() == (isTyped == true ? 1 : 0));
    }
    RenderGraphDocument reopened;
    REQUIRE(reopened.Load(package, ROOT_GRAPH) == RenderGraphDocumentStatus::Ok);
    const RenderGraphRecoveryStore store(qEnvironmentVariable("LUDUS_EDITOR_RECOVERY_DIRECTORY"));
    CHECK(store.Find(reopened).isEmpty() == true);
}

TEST_CASE("A focused field that rounds its authored value keeps it until someone edits it",
          "[editor][render-graph][unsaved-changes]")
{
    QTemporaryDir project;
    const QString package = MakePackage(project);
    const QString graphPath = QDir(package).filePath(ROOT_GRAPH);
    QJsonObject graph = QJsonDocument::fromJson(ReadFile(graphPath)).object();
    QJsonArray configurations = graph.value(QStringLiteral("configurations")).toArray();
    QJsonObject configuration = configurations.at(0).toObject();
    QJsonArray nodes = configuration.value(QStringLiteral("nodes")).toArray();
    nodes.append(QJsonObject{{QStringLiteral("id"), QStringLiteral("tone")},
                             {QStringLiteral("kind"), QStringLiteral("ToneMap")},
                             {QStringLiteral("exposure"), LONG_EXPOSURE}});
    configuration.insert(QStringLiteral("nodes"), nodes);
    configurations.replace(0, configuration);
    graph.insert(QStringLiteral("configurations"), configurations);
    WriteFile(graphPath, QJsonDocument(graph).toJson());
    const QString manifestPath = QDir(package).filePath(QStringLiteral("main.lushader.json"));
    QJsonObject manifest = QJsonDocument::fromJson(ReadFile(manifestPath)).object();
    manifest.insert(QStringLiteral("settings"),
                    QJsonArray{QJsonObject{{QStringLiteral("id"), QStringLiteral("SCALE")},
                                           {QStringLiteral("label"), QStringLiteral("Scale")},
                                           {QStringLiteral("type"), QStringLiteral("Float32")},
                                           {QStringLiteral("minimum"), 0},
                                           {QStringLiteral("maximum"), 1},
                                           {QStringLiteral("value"), LONG_SETTING}}});
    WriteFile(manifestPath, QJsonDocument(manifest).toJson());

    RendererWorkspace workspace({});
    QWidget properties;
    QVBoxLayout* layout = new QVBoxLayout(&properties);
    layout->addWidget(workspace.TakeInspectorPanel(&properties));
    workspace.SetProject(project.path(), 1);
    REQUIRE(workspace.OpenGraph(graphPath) == true);
    REQUIRE(workspace.SelectNode(ROOT_GRAPH, QStringLiteral("Default"), QStringLiteral("tone")) == true);
    workspace.show();
    properties.show();
    QToolButton* settingsOrNull = properties.findChild<QToolButton*>(QStringLiteral("renderGraphToggleSettings"));
    REQUIRE(settingsOrNull != nullptr);
    settingsOrNull->setChecked(true);
    const QString field = GENERATE(as<QString>{},
                                   QStringLiteral("renderGraphField_exposure"),
                                   QStringLiteral("renderGraphSetting_SCALE"));
    CAPTURE(field.toStdString());
    QDoubleSpinBox* valueOrNull = properties.findChild<QDoubleSpinBox*>(field);
    REQUIRE(valueOrNull != nullptr);
    const UnsavedGraphPrompt prompt(QMessageBox::Cancel);

    tests::SettleFocus(*valueOrNull);
    CHECK(workspace.ConfirmDiscard() == true);
    CHECK(valueOrNull->hasFocus() == false);
    CHECK(prompt.GetCount() == 0);
    CHECK(workspace.IsDirty() == false);

    tests::SettleFocus(*valueOrNull);
    valueOrNull->selectAll();
    QTest::keyClicks(valueOrNull, QStringLiteral("1"));
    CHECK(workspace.ConfirmDiscard() == false);
    CHECK(prompt.GetCount() == 1);
    CHECK(workspace.IsDirty() == true);
}

TEST_CASE("The render graph outline and views keep one position and size across views",
          "[editor][render-graph][layout]")
{
    QTemporaryDir project;
    const QString package = MakePackage(project);
    RendererWorkspace workspace({FindPython(), {}, QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT)});
    workspace.resize(CREATION_WORKSPACE_WIDTH, CREATION_WORKSPACE_HEIGHT);
    workspace.SetProject(project.path(), 1);
    REQUIRE(workspace.OpenGraph(QDir(package).filePath(ROOT_GRAPH)) == true);
    workspace.SetLivePreview(false);
    workspace.show();
    QCoreApplication::processEvents();
    QTabWidget* viewsOrNull = workspace.findChild<QTabWidget*>(QStringLiteral("renderGraphViews"));
    QTreeWidget* treeOrNull = workspace.findChild<QTreeWidget*>(QStringLiteral("renderGraphTree"));
    REQUIRE(viewsOrNull != nullptr);
    REQUIRE(treeOrNull != nullptr);

    const auto showView = [viewsOrNull](const QString& name) {
        for (int32 index = 0; index < viewsOrNull->count(); ++index)
        {
            if (viewsOrNull->tabText(index) == name)
            {
                viewsOrNull->setCurrentIndex(index);
            }
        }
        QCoreApplication::processEvents();
    };
    const auto outlineRect = [&workspace, treeOrNull]() {
        return QRect(treeOrNull->mapTo(&workspace, QPoint(0, 0)), treeOrNull->size());
    };
    const auto viewsRect = [&workspace, viewsOrNull]() {
        return QRect(viewsOrNull->mapTo(&workspace, QPoint(0, 0)), viewsOrNull->size());
    };

    // The first view shown is the baseline: switching views must not move the outline or the content.
    REQUIRE(viewsOrNull->tabText(viewsOrNull->currentIndex()) == QStringLiteral("Canvas"));
    const QRect outline = outlineRect();
    const QRect views = viewsRect();
    REQUIRE(outline.height() > 0);
    for (const QString& name :
         {QStringLiteral("Canvas"), QStringLiteral("Scripts"), QStringLiteral("Variables"), QStringLiteral("Plan")})
    {
        showView(name);
        INFO(name.toStdString());
        CHECK(viewsOrNull->tabText(viewsOrNull->currentIndex()) == name);
        CHECK(outlineRect() == outline);
        CHECK(viewsRect() == views);
    }
}

TEST_CASE("Empty render graph views show one centred empty state", "[editor][render-graph][layout]")
{
    QTemporaryDir project;
    const QString package = MakePackage(project);
    RendererWorkspace workspace({FindPython(), {}, QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT)});
    workspace.resize(CREATION_WORKSPACE_WIDTH, CREATION_WORKSPACE_HEIGHT);
    workspace.SetProject(project.path(), 1);
    REQUIRE(workspace.OpenGraph(QDir(package).filePath(ROOT_GRAPH)) == true);
    workspace.SetLivePreview(false);
    workspace.show();
    QCoreApplication::processEvents();
    QTabWidget* viewsOrNull = workspace.findChild<QTabWidget*>(QStringLiteral("renderGraphViews"));
    REQUIRE(viewsOrNull != nullptr);
    const auto showView = [viewsOrNull](const QString& name) {
        for (int32 index = 0; index < viewsOrNull->count(); ++index)
        {
            if (viewsOrNull->tabText(index) == name)
            {
                viewsOrNull->setCurrentIndex(index);
            }
        }
        QCoreApplication::processEvents();
    };

    showView(QStringLiteral("Scripts"));
    QLabel* scriptsEmptyOrNull = workspace.findChild<QLabel*>(QStringLiteral("renderScriptsEmptyState"));
    QWidget* scriptCodeOrNull = workspace.findChild<QWidget*>(QStringLiteral("renderScriptCodePane"));
    QTreeWidget* scriptListOrNull = workspace.findChild<QTreeWidget*>(QStringLiteral("renderScriptsList"));
    REQUIRE(scriptsEmptyOrNull != nullptr);
    REQUIRE(scriptCodeOrNull != nullptr);
    REQUIRE(scriptListOrNull != nullptr);
    CHECK(scriptsEmptyOrNull->isVisible() == true);
    CHECK(scriptsEmptyOrNull->alignment().testFlag(Qt::AlignHCenter) == true);
    CHECK(scriptCodeOrNull->isVisible() == false);
    CHECK(scriptListOrNull->isVisible() == false);
    QPushButton* addScriptOrNull = workspace.findChild<QPushButton*>(QStringLiteral("renderScriptsAdd"));
    REQUIRE(addScriptOrNull != nullptr);
    CHECK(addScriptOrNull->isVisible() == true);

    showView(QStringLiteral("Variables"));
    QLabel* variablesEmptyOrNull = workspace.findChild<QLabel*>(QStringLiteral("renderVariablesEmptyState"));
    REQUIRE(variablesEmptyOrNull != nullptr);
    CHECK(variablesEmptyOrNull->isVisible() == true);
    CHECK(variablesEmptyOrNull->alignment().testFlag(Qt::AlignHCenter) == true);

    showView(QStringLiteral("Plan"));
    QLabel* planEmptyOrNull = workspace.findChild<QLabel*>(QStringLiteral("renderGraphPlanEmpty"));
    QTabWidget* planViewsOrNull = workspace.findChild<QTabWidget*>(QStringLiteral("renderGraphPlanViews"));
    REQUIRE(planEmptyOrNull != nullptr);
    REQUIRE(planViewsOrNull != nullptr);
    CHECK(planEmptyOrNull->isVisible() == true);
    CHECK(planViewsOrNull->isVisible() == false);
    QPushButton* revealOrNull = workspace.findChild<QPushButton*>(QStringLiteral("renderGraphRevealPlanOperation"));
    REQUIRE(revealOrNull != nullptr);
    CHECK(revealOrNull->isVisible() == false);
}
