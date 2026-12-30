#include "widget_fixture.h"

#include "internal/renderer_workspace.h"

#include <catch2/catch_test_macros.hpp>

#include <QAbstractButton>
#include <QAction>
#include <QApplication>
#include <QClipboard>
#include <QContextMenuEvent>
#include <QDialog>
#include <QDir>
#include <QDoubleSpinBox>
#include <QFile>
#include <QFileInfo>
#include <QGraphicsPathItem>
#include <QGraphicsScene>
#include <QInputDialog>
#include <QJsonDocument>
#include <QKeySequence>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QMimeData>
#include <QPen>
#include <QPushButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QSettings>
#include <QSignalSpy>
#include <QSplitter>
#include <QTabWidget>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>
#include <QToolButton>
#include <QTreeWidget>
#include <QTreeWidgetItemIterator>
#include <QVBoxLayout>

using namespace ludus::editor;
using namespace ludus::foundation;
namespace
{
const QString ROOT = QStringLiteral("main.lurender.json");
const QString LIBRARY = QStringLiteral("library.lurender.json");
const QString DEFAULT = QStringLiteral("Default");
const QStringList GROUP{QStringLiteral("texture"), QStringLiteral("output")};

QString MakeSelectionPackage(const QTemporaryDir& project)
{
    const QString package = QDir(project.path()).filePath(QStringLiteral("graphs"));
    REQUIRE(QDir().mkpath(package) == true);
    const QByteArray bytes = R"({"version":1,"id":"Main","default":"Default","configurations":[
        {"id":"Default","inputs":[],"outputs":[],"nodes":[
            {"id":"texture","kind":"Target","type":"ColorTexture","format":"RGBA8Unorm",
             "extent":[640,360],"samples":1,"imported":false,"initialized":false,"presentation":false},
            {"id":"output","kind":"Export","type":"ColorTexture"},
            {"id":"camera","kind":"Camera","active":true,"role":"Offscreen","target_type":"ColorTexture"}],
         "edges":[{"from":"texture.texture","to":"output.texture"},
                  {"from":"texture.texture","to":"camera.target"}],
         "layout":{"positions":[{"node":"texture","x":0,"y":0},{"node":"output","x":300,"y":0},
                                    {"node":"camera","x":0,"y":250}]}}]})";
    const QByteArray canonical = EncodeCanonicalJson(QJsonDocument::fromJson(bytes).object());
    for (const QString& name : {ROOT, LIBRARY})
    {
        QFile file(QDir(package).filePath(name));
        REQUIRE(file.open(QIODevice::WriteOnly) == true);
        REQUIRE(file.write(canonical) == canonical.size());
    }
    return package;
}

QJsonObject ReadConfiguration(const RenderGraphDocument& document, const QString& file, const QString& identity)
{
    QJsonObject graph;
    REQUIRE(document.GetGraph(file, graph) == true);
    const QJsonArray configurations = graph.value(QStringLiteral("configurations")).toArray();
    for (const QJsonValueConstRef value : configurations)
    {
        if (value.toObject().value(QStringLiteral("id")).toString() == identity)
        {
            return value.toObject();
        }
    }
    return {};
}

QVector<RenderGraphNodePosition> GetPositions()
{
    return {{QStringLiteral("texture"), 0, 0}, {QStringLiteral("output"), 300, 0}};
}

QTreeWidgetItem* FindNode(QTreeWidget& inoutTree, const QString& file, const QString& node)
{
    for (QTreeWidgetItemIterator item(&inoutTree); *item != nullptr; ++item)
    {
        if ((*item)->data(0, Qt::UserRole).toString() == file && (*item)->data(0, Qt::UserRole + 2).toString() == node)
        {
            return *item;
        }
    }
    return nullptr;
}

void OpenSelectionPackage(RendererWorkspace& inoutWorkspace, const QTemporaryDir& project)
{
    const QString package = MakeSelectionPackage(project);
    inoutWorkspace.SetProject(project.path(), 1);
    REQUIRE(inoutWorkspace.OpenGraph(QDir(package).filePath(ROOT)) == true);
    inoutWorkspace.SetLivePreview(false);
    inoutWorkspace.resize(1200, 800);
    inoutWorkspace.show();
    QCoreApplication::processEvents();
    REQUIRE(inoutWorkspace.SelectNode(ROOT, DEFAULT, {}) == true);
}

/// Leave an unsaved configuration in the draft and rewrite the root graph on disk, as another program does.
/// Returns the bytes now on disk; ReloadSourcesFromDisk then reports the conflict.
QByteArray ChangeSourceOnBothSides(RendererWorkspace& inoutWorkspace, const QTemporaryDir& project)
{
    REQUIRE(inoutWorkspace.CreateConfiguration(QStringLiteral("Local")) == true);
    REQUIRE(inoutWorkspace.SelectNode(ROOT, DEFAULT, {}) == true);
    QFile file(QDir(project.path()).filePath(QStringLiteral("graphs/") + ROOT));
    REQUIRE(file.open(QIODevice::ReadWrite) == true);
    const QByteArray bytes = file.readAll() + '\n';
    REQUIRE(file.seek(0) == true);
    REQUIRE(file.write(bytes) == bytes.size());
    return bytes;
}

/// Report the waiting conflict directly instead of waiting for the source watch.
void FindSourceConflict(RendererWorkspace& inoutWorkspace)
{
    REQUIRE(inoutWorkspace.ReloadSourcesFromDisk() == false);
    REQUIRE(inoutWorkspace.GetRenderProblem().contains(QStringLiteral("External sources changed")) == true);
}
} // namespace

TEST_CASE("Node transfers remap internal edges and layout in one history step", "[editor][render-graph][clipboard]")
{
    QTemporaryDir project;
    RenderGraphDocument document;
    REQUIRE(document.Load(MakeSelectionPackage(project), ROOT) == RenderGraphDocumentStatus::Ok);
    QJsonObject payload;
    QString error;
    REQUIRE(document.CopyNodes(ROOT, DEFAULT, GROUP, GetPositions(), payload, error) == RenderGraphDocumentStatus::Ok);
    CHECK(payload.value(QStringLiteral("edges")).toArray().size() == 1);
    const QByteArray before = document.GetDraft(ROOT);
    QStringList created;
    REQUIRE(document.PasteNodes(ROOT, DEFAULT, payload, 40, 80, created, error) == RenderGraphDocumentStatus::Ok);
    CHECK(created == QStringList{QStringLiteral("texture_2"), QStringLiteral("output_2")});
    const QJsonObject configuration = ReadConfiguration(document, ROOT, DEFAULT);
    CHECK(configuration.value(QStringLiteral("nodes")).toArray().size() == 5);
    const QJsonObject edge = configuration.value(QStringLiteral("edges")).toArray().last().toObject();
    CHECK(edge.value(QStringLiteral("from")).toString() == QStringLiteral("texture_2.texture"));
    CHECK(edge.value(QStringLiteral("to")).toString() == QStringLiteral("output_2.texture"));
    const QJsonArray layout =
        configuration.value(QStringLiteral("layout")).toObject().value(QStringLiteral("positions")).toArray();
    CHECK(layout.last().toObject().value(QStringLiteral("x")).toInt() == 340);
    CHECK(layout.last().toObject().value(QStringLiteral("y")).toInt() == 80);
    CHECK(document.GetRevision() == 1);
    const QByteArray pasted = document.GetDraft(ROOT);
    REQUIRE(document.Undo() == true);
    CHECK(document.GetDraft(ROOT) == before);
    REQUIRE(document.Redo() == true);
    CHECK(document.GetDraft(ROOT) == pasted);
    REQUIRE(document.RemoveNodes(ROOT, DEFAULT, created) == RenderGraphDocumentStatus::Ok);
    CHECK(document.GetDraft(ROOT) == before);
    REQUIRE(document.Undo() == true);
    CHECK(document.GetDraft(ROOT) == pasted);
}

TEST_CASE("Configurations and node groups can be created pasted and saved across graph files",
          "[editor][render-graph][clipboard]")
{
    QTemporaryDir project;
    const QString package = MakeSelectionPackage(project);
    RenderGraphDocument document;
    REQUIRE(document.Load(package, ROOT) == RenderGraphDocumentStatus::Ok);
    QJsonObject payload;
    QString error;
    REQUIRE(document.CopyNodes(ROOT, DEFAULT, GROUP, GetPositions(), payload, error) == RenderGraphDocumentStatus::Ok);
    const QByteArray source = document.GetDraft(ROOT);
    const QByteArray original = document.GetDraft(LIBRARY);
    REQUIRE(document.AddConfiguration(LIBRARY, QStringLiteral("Alternate")) == RenderGraphDocumentStatus::Ok);
    const QByteArray empty = document.GetDraft(LIBRARY);
    CHECK(document.AddConfiguration(LIBRARY, QStringLiteral("Alternate")) == RenderGraphDocumentStatus::InvalidEdit);
    CHECK(document.AddConfiguration(LIBRARY, QStringLiteral("bad name")) == RenderGraphDocumentStatus::InvalidEdit);
    CHECK(document.GetDraft(LIBRARY) == empty);
    QStringList created;
    REQUIRE(document.PasteNodes(LIBRARY, QStringLiteral("Alternate"), payload, 0, 0, created, error) ==
            RenderGraphDocumentStatus::Ok);
    CHECK(created == QStringList{QStringLiteral("texture"), QStringLiteral("output")});
    CHECK(document.GetDraft(ROOT) == source);
    CHECK(ReadConfiguration(document, LIBRARY, QStringLiteral("Alternate"))
              .value(QStringLiteral("nodes"))
              .toArray()
              .size() == 2);
    QStringList saved;
    REQUIRE(document.Save(saved) == RenderGraphDocumentStatus::Ok);
    RenderGraphDocument reopened;
    REQUIRE(reopened.Load(package, ROOT) == RenderGraphDocumentStatus::Ok);
    CHECK(reopened.GetDraft(LIBRARY) == document.GetDraft(LIBRARY));
    REQUIRE(document.Undo() == true);
    CHECK(document.GetDraft(LIBRARY) == empty);
    REQUIRE(document.Undo() == true);
    CHECK(document.GetDraft(LIBRARY) == original);
    REQUIRE(document.Redo() == true);
    CHECK(document.GetDraft(LIBRARY) == empty);
}

TEST_CASE("Invalid clipboard edits preserve draft revision and output parameters", "[editor][render-graph][clipboard]")
{
    QTemporaryDir project;
    RenderGraphDocument document;
    REQUIRE(document.Load(MakeSelectionPackage(project), ROOT) == RenderGraphDocumentStatus::Ok);
    QJsonObject payload;
    QString error;
    REQUIRE(document.CopyNodes(ROOT, DEFAULT, GROUP, GetPositions(), payload, error) == RenderGraphDocumentStatus::Ok);
    const QByteArray before = document.GetDraft(ROOT);
    QStringList created{QStringLiteral("preserved")};
    SECTION("Unknown node in a removal group")
    {
        CHECK(document.RemoveNodes(ROOT, DEFAULT, {QStringLiteral("texture"), QStringLiteral("missing")}) ==
              RenderGraphDocumentStatus::InvalidEdit);
    }
    SECTION("Missing layout record")
    {
        payload.insert(QStringLiteral("positions"), QJsonArray{});
        CHECK(document.PasteNodes(ROOT, DEFAULT, payload, 0, 0, created, error) ==
              RenderGraphDocumentStatus::InvalidEdit);
    }
    SECTION("Foreign endpoint")
    {
        payload.insert(QStringLiteral("edges"),
                       QJsonArray{QJsonObject{{QStringLiteral("from"), QStringLiteral("camera.view")},
                                              {QStringLiteral("to"), QStringLiteral("output.texture")}}});
        CHECK(document.PasteNodes(ROOT, DEFAULT, payload, 0, 0, created, error) ==
              RenderGraphDocumentStatus::InvalidEdit);
    }
    SECTION("Coordinate overflow")
    {
        CHECK(document.PasteNodes(ROOT, DEFAULT, payload, RenderGraphDocument::MAX_COORDINATE, 0, created, error) ==
              RenderGraphDocumentStatus::InvalidEdit);
    }
    CHECK(created == QStringList{QStringLiteral("preserved")});
    CHECK(document.GetDraft(ROOT) == before);
    CHECK(document.GetRevision() == 0);
    CHECK(document.CanUndo() == false);
}

TEST_CASE("Canvas box selection and panning are separate gestures", "[editor][render-graph][clipboard][selection]")
{
    QTemporaryDir project;
    RendererWorkspace workspace({});
    OpenSelectionPackage(workspace, project);
    RenderGraphCanvas& canvas = workspace.GetCanvas();
    canvas.resetTransform();
    canvas.centerOn(300, 150);
    const QPoint first = canvas.mapFromScene(QPointF(-20, -20));
    const QPoint last = canvas.mapFromScene(QPointF(510, 100));
    const QTransform transform = canvas.viewportTransform();
    QTest::mousePress(canvas.viewport(), Qt::LeftButton, Qt::NoModifier, first);
    QTest::mouseMove(canvas.viewport(), last);
    QTest::mouseRelease(canvas.viewport(), Qt::LeftButton, Qt::NoModifier, last);
    CHECK(canvas.GetSelectedNodes() == QStringList{QStringLiteral("output"), QStringLiteral("texture")});
    CHECK(canvas.viewportTransform() == transform);
    QTreeWidget* tree = workspace.findChild<QTreeWidget*>(QStringLiteral("renderGraphTree"));
    REQUIRE(tree != nullptr);
    CHECK(tree->selectedItems().size() == 2);
    const QStringList selected = canvas.GetSelectedNodes();
    QTest::mousePress(canvas.viewport(), Qt::MiddleButton, Qt::NoModifier, first);
    QTest::mouseMove(canvas.viewport(), first + QPoint(40, 30));
    QTest::mouseRelease(canvas.viewport(), Qt::MiddleButton, Qt::NoModifier, first + QPoint(40, 30));
    CHECK(canvas.viewportTransform() != transform);
    const QTransform afterMiddle = canvas.viewportTransform();
    QTest::keyPress(&canvas, Qt::Key_Space);
    QTest::mousePress(canvas.viewport(), Qt::LeftButton, Qt::NoModifier, first);
    QTest::mouseMove(canvas.viewport(), first + QPoint(20, 20));
    QTest::mouseRelease(canvas.viewport(), Qt::LeftButton, Qt::NoModifier, first + QPoint(20, 20));
    QTest::keyRelease(&canvas, Qt::Key_Space);
    CHECK(canvas.viewportTransform() != afterMiddle);
    CHECK(canvas.GetSelectedNodes() == selected);
    CHECK(workspace.GetDocument().GetRevision() == 0);
}

TEST_CASE("Source tree group right click preserves selection and copies the complete group",
          "[editor][render-graph][clipboard][selection]")
{
    QTemporaryDir project;
    RendererWorkspace workspace({});
    OpenSelectionPackage(workspace, project);
    QTreeWidget* tree = workspace.findChild<QTreeWidget*>(QStringLiteral("renderGraphTree"));
    REQUIRE(tree != nullptr);
    QTreeWidgetItem* texture = FindNode(*tree, ROOT, QStringLiteral("texture"));
    QTreeWidgetItem* output = FindNode(*tree, ROOT, QStringLiteral("output"));
    REQUIRE(texture != nullptr);
    REQUIRE(output != nullptr);
    tree->setCurrentItem(texture);
    output->setSelected(true);
    REQUIRE(tree->selectedItems().size() == 2);
    QTimer::singleShot(0, &workspace, [&workspace, tree]() {
        QMenu* menuOrNull = workspace.findChild<QMenu*>(QStringLiteral("renderGraphNodeMenu"));
        REQUIRE(menuOrNull != nullptr);
        CHECK(tree->selectedItems().size() == 2);
        QAction* copy = menuOrNull->findChild<QAction*>(QStringLiteral("renderGraphCopyNodes"));
        REQUIRE(copy != nullptr);
        CHECK(copy->isEnabled() == true);
        copy->trigger();
        menuOrNull->close();
    });
    const QPoint point = tree->visualItemRect(output).center();
    // Include the native press as well as the menu event, so selection behavior is exercised.
    QTest::mousePress(tree->viewport(), Qt::RightButton, Qt::NoModifier, point);
    QTest::mouseRelease(tree->viewport(), Qt::RightButton, Qt::NoModifier, point);
    Q_EMIT tree->customContextMenuRequested(point);
    REQUIRE(workspace.CreateConfiguration(QStringLiteral("Pasted")) == true);
    REQUIRE(workspace.PasteNodes(QPointF(100, 100)) == true);
    CHECK(workspace.GetCanvas().GetSelectedNodes().size() == 2);
    const QJsonObject configuration = ReadConfiguration(workspace.GetDocument(), ROOT, QStringLiteral("Pasted"));
    CHECK(configuration.value(QStringLiteral("nodes")).toArray().size() == 2);
    CHECK(configuration.value(QStringLiteral("edges")).toArray().size() == 1);
    workspace.Undo();
    CHECK(workspace.GetCanvas().GetNodeCount() == 0);
    workspace.Undo();
    CHECK(workspace.GetCanvas().GetConfiguration() == DEFAULT);
}

TEST_CASE("The canvas menu selects every node like the Select All key", "[editor][render-graph][selection]")
{
    QTemporaryDir project;
    RendererWorkspace workspace({});
    OpenSelectionPackage(workspace, project);
    RenderGraphCanvas& canvas = workspace.GetCanvas();
    QTest::keySequence(&canvas, QKeySequence(QKeySequence::SelectAll));
    const QStringList expected = canvas.GetSelectedNodes();
    REQUIRE(expected.size() == 3);
    canvas.SelectNode(QString());
    REQUIRE(canvas.GetSelectedNodes().isEmpty() == true);
    bool hasTriggered = false;
    QTimer::singleShot(0, &workspace, [&workspace, &hasTriggered]() {
        QMenu* menuOrNull = workspace.findChild<QMenu*>(QStringLiteral("renderGraphBackgroundMenu"));
        REQUIRE(menuOrNull != nullptr);
        QAction* selectAllOrNull = menuOrNull->findChild<QAction*>(QStringLiteral("renderGraphSelectAllNodes"));
        REQUIRE(selectAllOrNull != nullptr);
        CHECK(selectAllOrNull->isEnabled() == true);
        CHECK(selectAllOrNull->shortcut() == QKeySequence(QKeySequence::SelectAll));
        selectAllOrNull->trigger();
        hasTriggered = true;
        menuOrNull->close();
    });
    Q_EMIT canvas.ContextMenuRequested(QString(), canvas.viewport()->mapToGlobal(QPoint(1, 1)));
    REQUIRE(hasTriggered == true);
    CHECK(canvas.GetSelectedNodes() == expected);
    const QTreeWidget* treeOrNull = workspace.findChild<QTreeWidget*>(QStringLiteral("renderGraphTree"));
    REQUIRE(treeOrNull != nullptr);
    CHECK(treeOrNull->selectedItems().size() == expected.size());
    CHECK(workspace.GetDocument().GetRevision() == 0);
}

TEST_CASE("Canvas keyboard copy paste and group deletion share document history",
          "[editor][render-graph][clipboard][selection]")
{
    QTemporaryDir project;
    RendererWorkspace workspace({});
    OpenSelectionPackage(workspace, project);
    RenderGraphCanvas& canvas = workspace.GetCanvas();
    QTest::keySequence(&canvas, QKeySequence(QKeySequence::SelectAll));
    REQUIRE(canvas.GetSelectedNodes().size() == 3);
    const QPoint camera = canvas.mapFromScene(canvas.GetNodePosition(QStringLiteral("camera")) + QPointF(30, 10));
    QTest::mouseClick(canvas.viewport(), Qt::LeftButton, Qt::ControlModifier, camera);
    CHECK(canvas.GetSelectedNodes().size() == 2);
    CHECK(workspace.GetSelection().endsWith(QStringLiteral("/camera")) == false);
    QTest::keySequence(&canvas, QKeySequence(QKeySequence::SelectAll));
    QTest::keySequence(&canvas, QKeySequence(QKeySequence::Copy));
    QTest::keySequence(&canvas, QKeySequence(QKeySequence::Paste));
    CHECK(canvas.GetNodeCount() == 6);
    CHECK(canvas.GetSelectedNodes().size() == 3);
    CHECK(workspace.GetDocument().GetRevision() == 1);
    QTest::keyClick(&canvas, Qt::Key_Delete);
    CHECK(canvas.GetNodeCount() == 3);
    CHECK(workspace.GetDocument().GetRevision() == 2);
    workspace.Undo();
    CHECK(canvas.GetNodeCount() == 6);
    workspace.Undo();
    CHECK(canvas.GetNodeCount() == 3);
}

TEST_CASE("Every way of deleting nodes edits the draft while an external source conflict waits",
          "[editor][render-graph][selection][source-conflict]")
{
    QTemporaryDir project;
    RendererWorkspace workspace({});
    OpenSelectionPackage(workspace, project);
    RenderGraphCanvas& canvas = workspace.GetCanvas();
    QWidget* properties = workspace.findChild<QWidget*>(QStringLiteral("renderGraphProperties"));
    QTreeWidget* tree = workspace.findChild<QTreeWidget*>(QStringLiteral("renderGraphTree"));
    REQUIRE(properties != nullptr);
    REQUIRE(tree != nullptr);
    const QByteArray external = ChangeSourceOnBothSides(workspace, project);
    FindSourceConflict(workspace);
    const QByteArray before = workspace.GetDocument().GetDraft(ROOT);
    const uint64 revision = workspace.GetDocument().GetRevision();
    const auto select = [&canvas](const QStringList& nodes) {
        canvas.SelectNodes(nodes);
        Q_EMIT canvas.NodesSelected(nodes);
        REQUIRE(canvas.GetSelectedNodes().size() == nodes.size());
    };
    const auto removeFromMenu = [&workspace, &canvas](const QString& node) {
        QTimer::singleShot(0, &workspace, [&workspace]() {
            QMenu* menuOrNull = workspace.findChild<QMenu*>(QStringLiteral("renderGraphNodeMenu"));
            REQUIRE(menuOrNull != nullptr);
            QAction* removeOrNull = menuOrNull->findChild<QAction*>(QStringLiteral("renderGraphRemoveNodeAction"));
            REQUIRE(removeOrNull != nullptr);
            CHECK(removeOrNull->isEnabled() == true);
            menuOrNull->close();
            removeOrNull->trigger();
        });
        Q_EMIT canvas.ContextMenuRequested(node, canvas.mapToGlobal(QPoint()));
    };
    QStringList removed = GROUP;
    SECTION("canvas Delete with one node")
    {
        properties->hide();
        removed = {GROUP.first()};
        select(removed);
        QTest::keyClick(&canvas, Qt::Key_Delete);
    }
    SECTION("canvas Delete with a group")
    {
        properties->hide();
        select(removed);
        QTest::keyClick(&canvas, Qt::Key_Delete);
    }
    SECTION("canvas menu with one node")
    {
        properties->hide();
        removed = {GROUP.first()};
        select(removed);
        removeFromMenu(removed.first());
    }
    SECTION("canvas menu with a group")
    {
        properties->hide();
        select(removed);
        removeFromMenu(removed.first());
    }
    SECTION("tree Delete with a group")
    {
        properties->hide();
        QTreeWidgetItem* first = FindNode(*tree, ROOT, GROUP.first());
        QTreeWidgetItem* last = FindNode(*tree, ROOT, GROUP.last());
        REQUIRE(first != nullptr);
        REQUIRE(last != nullptr);
        tree->setCurrentItem(first);
        last->setSelected(true);
        REQUIRE(tree->selectedItems().size() == GROUP.size());
        tree->setFocus();
        QCoreApplication::processEvents();
        QTest::keyClick(tree, Qt::Key_Delete);
    }
    SECTION("Properties button")
    {
        select(removed);
        QPushButton* buttonOrNull = properties->findChild<QPushButton*>(QStringLiteral("renderGraphRemoveNode"));
        REQUIRE(buttonOrNull != nullptr);
        buttonOrNull->click();
    }
    for (const QString& node : removed)
    {
        CHECK(canvas.HasNode(node) == false);
    }
    CHECK(canvas.HasNode(QStringLiteral("camera")) == true);
    CHECK(workspace.GetDocument().GetRevision() == revision + 1);
    // The conflict still protects both sides: Save refuses, and replaces neither the draft nor the file.
    const QByteArray after = workspace.GetDocument().GetDraft(ROOT);
    CHECK(workspace.GetRenderProblem().contains(QStringLiteral("External sources changed")) == true);
    CHECK(workspace.Save() == false);
    CHECK(workspace.GetDocument().GetDraft(ROOT) == after);
    QFile file(QDir(project.path()).filePath(QStringLiteral("graphs/") + ROOT));
    REQUIRE(file.open(QIODevice::ReadOnly) == true);
    CHECK(file.readAll() == external);
    workspace.Undo();
    CHECK(workspace.GetDocument().GetDraft(ROOT) == before);
}

TEST_CASE("Rename Node explains a source conflict found while its menu is open",
          "[editor][render-graph][rename][source-conflict]")
{
    QTemporaryDir project;
    RendererWorkspace workspace({});
    OpenSelectionPackage(workspace, project);
    RenderGraphCanvas& canvas = workspace.GetCanvas();
    QWidget* properties = workspace.findChild<QWidget*>(QStringLiteral("renderGraphProperties"));
    REQUIRE(properties != nullptr);
    properties->hide();
    static_cast<void>(ChangeSourceOnBothSides(workspace, project));
    const QString node = GROUP.first();
    canvas.SelectNode(node);
    Q_EMIT canvas.NodesSelected({node});
    const QByteArray before = workspace.GetDocument().GetDraft(ROOT);
    bool hasOpenedDialog = false;
    QTimer::singleShot(0, &workspace, [&]() {
        QMenu* menuOrNull = workspace.findChild<QMenu*>(QStringLiteral("renderGraphNodeMenu"));
        REQUIRE(menuOrNull != nullptr);
        QAction* renameOrNull = menuOrNull->findChild<QAction*>(QStringLiteral("renderGraphRenameNodeAction"));
        REQUIRE(renameOrNull != nullptr);
        REQUIRE(renameOrNull->isEnabled() == true);
        // The source watch can report from the open menu's event loop, after the menu enabled its actions.
        FindSourceConflict(workspace);
        menuOrNull->close();
        QTimer::singleShot(0, &workspace, [&hasOpenedDialog]() {
            QDialog* dialogOrNull = qobject_cast<QDialog*>(QApplication::activeModalWidget());
            if (dialogOrNull != nullptr)
            {
                hasOpenedDialog = true;
                dialogOrNull->reject();
            }
        });
        renameOrNull->trigger();
    });
    Q_EMIT canvas.ContextMenuRequested(node, canvas.mapToGlobal(QPoint()));
    QCoreApplication::processEvents();
    CHECK(hasOpenedDialog == false);
    CHECK(workspace.GetStatusText().contains(QStringLiteral("before renaming a node")) == true);
    CHECK(workspace.GetStatusText().contains(QStringLiteral("Undo local edits or reopen the graph")) == true);
    CHECK(workspace.GetDocument().GetDraft(ROOT) == before);
}

TEST_CASE("Pasting into another package shares identical shaders and imports a changed one",
          "[editor][render-graph][clipboard]")
{
    QTemporaryDir sourceProject;
    QTemporaryDir destinationProject;
    const QString sourcePackage = MakeSelectionPackage(sourceProject);
    const QString destinationPackage = MakeSelectionPackage(destinationProject);
    for (const QString& package : {sourcePackage, destinationPackage})
    {
        QFile manifest(QDir(package).filePath(QStringLiteral("main.lushader.json")));
        REQUIRE(manifest.open(QIODevice::WriteOnly) == true);
        REQUIRE(manifest.write(
                    "{\"programs\":[{\"id\":\"Compute\",\"stage\":\"compute\",\"source\":\"shader.slang\"}]}") > 0);
        QFile shader(QDir(package).filePath(QStringLiteral("shader.slang")));
        REQUIRE(shader.open(QIODevice::WriteOnly) == true);
        REQUIRE(shader.write("void ShaderMain() {}\n") > 0);
    }
    RenderGraphDocument source;
    RenderGraphDocument destination;
    REQUIRE(source.Load(sourcePackage, ROOT) == RenderGraphDocumentStatus::Ok);
    REQUIRE(destination.Load(destinationPackage, ROOT) == RenderGraphDocumentStatus::Ok);
    const QJsonObject shader{{QStringLiteral("id"), QStringLiteral("main")},
                             {QStringLiteral("stage"), QStringLiteral("compute")},
                             {QStringLiteral("program"), QStringLiteral("Compute")}};
    const QJsonObject pipeline{{QStringLiteral("id"), QStringLiteral("compute")},
                               {QStringLiteral("kind"), QStringLiteral("ComputePipeline")},
                               {QStringLiteral("shaders"), QJsonArray{shader}}};
    REQUIRE(source.AddNode(ROOT, DEFAULT, pipeline) == RenderGraphDocumentStatus::Ok);
    QJsonObject payload;
    QString error;
    REQUIRE(source.CopyNodes(ROOT,
                             DEFAULT,
                             {QStringLiteral("compute")},
                             {{QStringLiteral("compute"), 0, 0}},
                             payload,
                             error) == RenderGraphDocumentStatus::Ok);
    const QByteArray before = destination.GetDraft(ROOT);
    QStringList created;
    REQUIRE(destination.PasteNodes(ROOT, DEFAULT, payload, 0, 0, created, error) == RenderGraphDocumentStatus::Ok);
    CHECK(destination.GetDraft(QStringLiteral("shader.slang")) == source.GetDraft(QStringLiteral("shader.slang")));
    CHECK(ReadConfiguration(destination, ROOT, DEFAULT).value(QStringLiteral("nodes")).toArray().last().toObject() ==
          pipeline);
    REQUIRE(destination.Undo() == true);
    CHECK(destination.GetDraft(ROOT) == before);
    const QByteArray different("void Different() {}\n");
    REQUIRE(destination.SetText(QStringLiteral("shader.slang"), different) == RenderGraphDocumentStatus::Ok);
    const QByteArray manifest = destination.GetDraft(QStringLiteral("main.lushader.json"));
    // budgets.programs is absent (0), so importing a second program needs an approved increase.
    RenderGraphTemplateBudgetIncrease budget;
    RenderGraphShaderImport imported;
    const uint64 revision = destination.GetRevision();
    REQUIRE(destination.PasteNodes(ROOT, DEFAULT, payload, 0, 0, created, error, &imported, &budget) ==
            RenderGraphDocumentStatus::Capacity);
    CHECK(budget.RequiredPrograms == 2);
    CHECK(error.contains(QStringLiteral("budgets.programs")) == true);
    CHECK(destination.GetRevision() == revision);
    budget.ApprovedPrograms = budget.RequiredPrograms;
    REQUIRE(destination.PasteNodes(ROOT, DEFAULT, payload, 0, 0, created, error, &imported, &budget) ==
            RenderGraphDocumentStatus::Ok);
    CHECK(destination.GetDraft(QStringLiteral("shader.slang")) == different);
    CHECK(destination.GetDraft(QStringLiteral("shader_2.slang")) == source.GetDraft(QStringLiteral("shader.slang")));
    CHECK(imported.Programs == QStringList{QStringLiteral("Compute2")});
    CHECK(imported.Sources == QStringList{QStringLiteral("shader_2.slang")});
    const QJsonObject pasted =
        ReadConfiguration(destination, ROOT, DEFAULT).value(QStringLiteral("nodes")).toArray().last().toObject();
    CHECK(pasted.value(QStringLiteral("shaders")).toArray().at(0).toObject().value(QStringLiteral("program")) ==
          QStringLiteral("Compute2"));
    REQUIRE(destination.Undo() == true);
    CHECK(destination.GetDraft(ROOT) == before);
    CHECK(destination.GetDraft(QStringLiteral("main.lushader.json")) == manifest);
    CHECK(destination.GetFiles().contains(QStringLiteral("shader_2.slang")) == false);
}

namespace
{
void WritePackageFile(const QString& package, const QString& file, const QByteArray& bytes)
{
    const QString path = QDir(package).filePath(file);
    REQUIRE(QDir().mkpath(QFileInfo(path).path()) == true);
    QFile output(path);
    REQUIRE(output.open(QIODevice::WriteOnly) == true);
    REQUIRE(output.write(bytes) == bytes.size());
}

QJsonObject MakeComputeNode(const QString& program)
{
    return QJsonObject{{QStringLiteral("id"), QStringLiteral("compute")},
                       {QStringLiteral("kind"), QStringLiteral("ComputePipeline")},
                       {QStringLiteral("shaders"),
                        QJsonArray{QJsonObject{{QStringLiteral("id"), QStringLiteral("main")},
                                               {QStringLiteral("stage"), QStringLiteral("compute")},
                                               {QStringLiteral("program"), program}}}}};
}

// Copy a compute node naming program Compute (shaders/compute.slang, which includes
// shaders/common.slang and names schema Hits and setting COUNT) and a Buffer whose struct comes
// from layout.slang.
QJsonObject CopyComputeGroup(const QTemporaryDir& project)
{
    const QString package = MakeSelectionPackage(project);
    WritePackageFile(package,
                     QStringLiteral("main.lushader.json"),
                     R"({"profiles":["metal"],"budgets":{"programs":4},
                         "schemas":[{"id":"Hits","fields":[{"id":"Distance","type":"Float"}]}],
                         "settings":[{"id":"COUNT","label":"Count","type":"UInt32","minimum":1,"maximum":8,"value":2},
                                     {"id":"UNUSED","label":"Unused","type":"UInt32","minimum":1,"maximum":8,"value":1}],
                         "programs":[{"id":"Compute","stage":"compute","source":"shaders/compute.slang",
                                      "function":"ShaderMain","input":"Hits","output":"Radiance","bindings":[]}]})");
    WritePackageFile(package,
                     QStringLiteral("shaders/compute.slang"),
                     "#include \"common.slang\"\nHits ShaderMain() { return MakeHits(COUNT); }\n");
    WritePackageFile(package,
                     QStringLiteral("shaders/common.slang"),
                     "Hits MakeHits(uint count) { Hits hits; return hits; }\n");
    WritePackageFile(package, QStringLiteral("layout.slang"), "struct EdgeRecord { float4 Begin; };\n");
    RenderGraphDocument source;
    REQUIRE(source.Load(package, ROOT) == RenderGraphDocumentStatus::Ok);
    const QJsonObject buffer{{QStringLiteral("id"), QStringLiteral("edges")},
                             {QStringLiteral("kind"), QStringLiteral("Buffer")},
                             {QStringLiteral("shader_struct"),
                              QJsonObject{{QStringLiteral("source"), QStringLiteral("layout.slang")},
                                          {QStringLiteral("type"), QStringLiteral("EdgeRecord")},
                                          {QStringLiteral("count"), 1}}}};
    REQUIRE(source.AddNode(ROOT, DEFAULT, MakeComputeNode(QStringLiteral("Compute"))) == RenderGraphDocumentStatus::Ok);
    REQUIRE(source.AddNode(ROOT, DEFAULT, buffer) == RenderGraphDocumentStatus::Ok);
    QJsonObject payload;
    QString error;
    REQUIRE(source.CopyNodes(ROOT,
                             DEFAULT,
                             {QStringLiteral("compute"), QStringLiteral("edges")},
                             {{QStringLiteral("compute"), 0, 0}, {QStringLiteral("edges"), 0, 200}},
                             payload,
                             error) == RenderGraphDocumentStatus::Ok);
    return payload;
}

QJsonObject ReadManifest(const RenderGraphDocument& document)
{
    return QJsonDocument::fromJson(document.GetDraft(QStringLiteral("main.lushader.json"))).object();
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the record list's field, then the record ID
QJsonObject FindManifestRecord(const QJsonObject& manifest, const QString& field, const QString& identity)
{
    for (const QJsonValueConstRef value : manifest.value(field).toArray())
    {
        if (value.toObject().value(QStringLiteral("id")).toString() == identity)
        {
            return value.toObject();
        }
    }
    return {};
}
} // namespace

TEST_CASE("Cross-package paste imports programs under free names without changing authored shaders",
          "[editor][render-graph][clipboard]")
{
    QTemporaryDir sourceProject;
    QTemporaryDir destinationProject;
    const QJsonObject payload = CopyComputeGroup(sourceProject);
    REQUIRE(payload.value(QStringLiteral("shaders")).toObject().value(QStringLiteral("settings")).toArray().size() ==
            1);
    const QString package = MakeSelectionPackage(destinationProject);
    const QByteArray manifest = EncodeCanonicalJson(QJsonDocument::fromJson(R"({"profiles":["metal"],
        "budgets":{"programs":4},
        "schemas":[{"id":"Hits","fields":[{"id":"Count","type":"UInt32"}]}],
        "settings":[{"id":"COUNT","label":"Count","type":"UInt32","minimum":1,"maximum":8,"value":5}],
        "programs":[{"id":"Compute","stage":"compute","source":"shaders/compute.slang",
                     "function":"ShaderMain","input":"Hits","output":"Radiance","bindings":[]}]})")
                                                        .object());
    const QByteArray compute("Hits ShaderMain() { Hits hits; return hits; }\n");
    const QByteArray common("// Destination helpers.\n");
    WritePackageFile(package, QStringLiteral("main.lushader.json"), manifest);
    WritePackageFile(package, QStringLiteral("shaders/compute.slang"), compute);
    WritePackageFile(package, QStringLiteral("shaders/common.slang"), common);
    RenderGraphDocument destination;
    REQUIRE(destination.Load(package, ROOT) == RenderGraphDocumentStatus::Ok);
    const QByteArray before = destination.GetDraft(ROOT);
    const QStringList files = destination.GetFiles();
    QStringList created;
    QString error;
    RenderGraphShaderImport imported;
    REQUIRE(destination.PasteNodes(ROOT, DEFAULT, payload, 0, 0, created, error, &imported) ==
            RenderGraphDocumentStatus::Ok);
    // Authored content is untouched; every collision moved the import to a numbered name.
    CHECK(destination.GetDraft(QStringLiteral("shaders/compute.slang")) == compute);
    CHECK(destination.GetDraft(QStringLiteral("shaders/common.slang")) == common);
    CHECK(destination.GetDraft(QStringLiteral("shaders/compute_2.slang")) ==
          QByteArray("#include \"common_2.slang\"\nHits2 ShaderMain() { return MakeHits(COUNT); }\n"));
    CHECK(destination.GetDraft(QStringLiteral("shaders/common_2.slang")) ==
          QByteArray("Hits2 MakeHits(uint count) { Hits2 hits; return hits; }\n"));
    CHECK(destination.GetDraft(QStringLiteral("layout.slang")) == QByteArray("struct EdgeRecord { float4 Begin; };\n"));
    const QJsonObject merged = ReadManifest(destination);
    const QJsonObject original = QJsonDocument::fromJson(manifest).object();
    CHECK(FindManifestRecord(merged, QStringLiteral("programs"), QStringLiteral("Compute")) ==
          FindManifestRecord(original, QStringLiteral("programs"), QStringLiteral("Compute")));
    CHECK(FindManifestRecord(merged, QStringLiteral("schemas"), QStringLiteral("Hits")) ==
          FindManifestRecord(original, QStringLiteral("schemas"), QStringLiteral("Hits")));
    const QJsonObject program = FindManifestRecord(merged, QStringLiteral("programs"), QStringLiteral("Compute2"));
    CHECK(program.value(QStringLiteral("source")) == QStringLiteral("shaders/compute_2.slang"));
    CHECK(program.value(QStringLiteral("input")) == QStringLiteral("Hits2"));
    CHECK(FindManifestRecord(merged, QStringLiteral("schemas"), QStringLiteral("Hits2"))
              .value(QStringLiteral("fields"))
              .toArray()
              .at(0)
              .toObject()
              .value(QStringLiteral("id")) == QStringLiteral("Distance"));
    // The identical setting is shared with its authored value; the unreferenced one is not copied.
    CHECK(merged.value(QStringLiteral("settings")).toArray().size() == 1);
    CHECK(FindManifestRecord(merged, QStringLiteral("settings"), QStringLiteral("COUNT"))
              .value(QStringLiteral("value")) == 5);
    CHECK(imported.Programs == QStringList{QStringLiteral("Compute2")});
    CHECK(imported.Declarations == QStringList{QStringLiteral("Hits2")});
    CHECK(imported.Sources.contains(QStringLiteral("layout.slang")) == true);
    CHECK(imported.Renamed.contains(QStringLiteral("Compute → Compute2")) == true);
    const QJsonArray nodes = ReadConfiguration(destination, ROOT, DEFAULT).value(QStringLiteral("nodes")).toArray();
    for (const QJsonValueConstRef value : nodes)
    {
        const QJsonObject node = value.toObject();
        if (node.value(QStringLiteral("id")) == QStringLiteral("compute"))
        {
            CHECK(node == MakeComputeNode(QStringLiteral("Compute2")));
        }
        if (node.value(QStringLiteral("id")) == QStringLiteral("edges"))
        {
            CHECK(node.value(QStringLiteral("shader_struct")).toObject().value(QStringLiteral("source")) ==
                  QStringLiteral("layout.slang"));
        }
    }
    // Pasting the same group again shares the copies the first paste imported.
    const QJsonObject first = ReadManifest(destination);
    REQUIRE(destination.PasteNodes(ROOT, DEFAULT, payload, 0, 400, created, error, &imported) ==
            RenderGraphDocumentStatus::Ok);
    CHECK(ReadManifest(destination) == first);
    CHECK(imported.Programs.isEmpty() == true);
    CHECK(imported.Sources.isEmpty() == true);
    REQUIRE(destination.Undo() == true);
    REQUIRE(destination.Undo() == true);
    CHECK(destination.GetDraft(ROOT) == before);
    CHECK(destination.GetDraft(QStringLiteral("main.lushader.json")) == manifest);
    CHECK(destination.GetFiles() == files);
}

TEST_CASE("Canvas paste into another package confirms the program budget with Properties hidden",
          "[editor][render-graph][clipboard][selection]")
{
    QTemporaryDir sourceProject;
    QTemporaryDir destinationProject;
    const QJsonObject payload = CopyComputeGroup(sourceProject);
    const QString package = MakeSelectionPackage(destinationProject);
    const QByteArray manifest = EncodeCanonicalJson(QJsonDocument::fromJson(R"({"profiles":["metal"],
        "budgets":{"programs":1},
        "programs":[{"id":"Other","stage":"compute","source":"other.slang",
                     "function":"ShaderMain","input":"Launch","output":"Radiance","bindings":[]}]})")
                                                        .object());
    WritePackageFile(package, QStringLiteral("main.lushader.json"), manifest);
    WritePackageFile(package, QStringLiteral("other.slang"), "float3 ShaderMain() { return 0; }\n");
    RendererWorkspace workspace({});
    workspace.SetProject(destinationProject.path(), 1);
    REQUIRE(workspace.OpenGraph(QDir(package).filePath(ROOT)) == true);
    workspace.SetLivePreview(false);
    workspace.resize(1200, 800);
    workspace.show();
    QCoreApplication::processEvents();
    REQUIRE(workspace.SelectNode(ROOT, DEFAULT, {}) == true);
    QWidget* properties = workspace.findChild<QWidget*>(QStringLiteral("renderGraphProperties"));
    REQUIRE(properties != nullptr);
    properties->hide();
    QMimeData* clipboardData = new QMimeData;
    clipboardData->setData(QStringLiteral("application/x-ludus-render-graph-nodes"),
                           QJsonDocument(payload).toJson(QJsonDocument::Compact));
    QApplication::clipboard()->setMimeData(clipboardData);
    RenderGraphCanvas& canvas = workspace.GetCanvas();
    const int32 nodeCount = canvas.GetNodeCount();
    const auto answer = [&workspace](bool shouldApprove) {
        QTimer::singleShot(0, &workspace, [shouldApprove]() {
            QMessageBox* confirmationOrNull = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
            REQUIRE(confirmationOrNull != nullptr);
            CHECK(confirmationOrNull->objectName() == QStringLiteral("renderGraphPasteBudgetConfirmation"));
            CHECK(confirmationOrNull->text().contains(QStringLiteral("from 1 to 2")) == true);
            CHECK(confirmationOrNull->defaultButton() == confirmationOrNull->button(QMessageBox::Cancel));
            for (QAbstractButton* button : confirmationOrNull->buttons())
            {
                if ((confirmationOrNull->buttonRole(button) == QMessageBox::AcceptRole) == shouldApprove)
                {
                    button->click();
                    return;
                }
            }
            FAIL("Confirmation button is missing");
        });
    };
    SECTION("Cancel keeps the draft")
    {
        answer(false);
        QTest::keySequence(&canvas, QKeySequence(QKeySequence::Paste));
        CHECK(canvas.GetNodeCount() == nodeCount);
        CHECK(workspace.GetDocument().GetRevision() == 0);
        CHECK(workspace.GetStatusText().contains(QStringLiteral("budgets.programs")) == true);
    }
    SECTION("Approval imports in one undo step")
    {
        answer(true);
        QTest::keySequence(&canvas, QKeySequence(QKeySequence::Paste));
        CHECK(canvas.GetNodeCount() == nodeCount + 2);
        CHECK(workspace.GetDocument().GetRevision() == 1);
        const QJsonObject merged = ReadManifest(workspace.GetDocument());
        CHECK(merged.value(QStringLiteral("budgets")).toObject().value(QStringLiteral("programs")) == 2);
        CHECK(FindManifestRecord(merged, QStringLiteral("programs"), QStringLiteral("Compute")).isEmpty() == false);
        CHECK(workspace.GetDocument().GetDraft(QStringLiteral("shaders/compute.slang")).isEmpty() == false);
        CHECK(workspace.GetStatusText().contains(QStringLiteral("imported their shaders")) == true);
        workspace.Undo();
        CHECK(canvas.GetNodeCount() == nodeCount);
        CHECK(workspace.GetDocument().GetDraft(QStringLiteral("main.lushader.json")) == manifest);
        CHECK(workspace.GetDocument().GetFiles().contains(QStringLiteral("shaders/compute.slang")) == false);
    }
}

TEST_CASE("Configuration and paste capacities fail without partial changes", "[editor][render-graph][clipboard]")
{
    QTemporaryDir project;
    RenderGraphDocument document;
    REQUIRE(document.Load(MakeSelectionPackage(project), ROOT) == RenderGraphDocumentStatus::Ok);
    SECTION("Configuration capacity")
    {
        for (int32 i = 1; i < RenderGraphDocument::MAX_CONFIGURATIONS; ++i)
        {
            REQUIRE(document.AddConfiguration(ROOT, QStringLiteral("Configuration") + QString::number(i)) ==
                    RenderGraphDocumentStatus::Ok);
        }
        const QByteArray before = document.GetDraft(ROOT);
        const uint64 revision = document.GetRevision();
        CHECK(document.AddConfiguration(ROOT, QStringLiteral("Overflow")) == RenderGraphDocumentStatus::Capacity);
        CHECK(document.GetDraft(ROOT) == before);
        CHECK(document.GetRevision() == revision);
    }
    SECTION("Node capacity")
    {
        QJsonObject payload;
        QString error;
        REQUIRE(document.CopyNodes(ROOT, DEFAULT, GROUP, GetPositions(), payload, error) ==
                RenderGraphDocumentStatus::Ok);
        QJsonObject graph;
        REQUIRE(document.GetGraph(ROOT, graph) == true);
        QJsonArray configurations = graph.value(QStringLiteral("configurations")).toArray();
        QJsonObject configuration = configurations.first().toObject();
        QJsonArray nodes = configuration.value(QStringLiteral("nodes")).toArray();
        while (nodes.size() < RenderGraphDocument::MAX_NODES - 1)
        {
            nodes.append(QJsonObject{{QStringLiteral("id"), QStringLiteral("scene") + QString::number(nodes.size())},
                                     {QStringLiteral("kind"), QStringLiteral("Scene")}});
        }
        configuration.insert(QStringLiteral("nodes"), nodes);
        configurations.replace(0, configuration);
        graph.insert(QStringLiteral("configurations"), configurations);
        REQUIRE(document.SetText(ROOT, EncodeCanonicalJson(graph)) == RenderGraphDocumentStatus::Ok);
        const QByteArray before = document.GetDraft(ROOT);
        const uint64 revision = document.GetRevision();
        QStringList created;
        CHECK(document.PasteNodes(ROOT, DEFAULT, payload, 0, 0, created, error) == RenderGraphDocumentStatus::Capacity);
        CHECK(document.GetDraft(ROOT) == before);
        CHECK(document.GetRevision() == revision);
    }
}

TEST_CASE("Canvas group move and context menu preserve every selected node",
          "[editor][render-graph][clipboard][selection]")
{
    QTemporaryDir project;
    QWidget inspectorHost;
    RendererWorkspace workspace({});
    OpenSelectionPackage(workspace, project);
    static_cast<void>(workspace.TakeInspectorPanel(&inspectorHost));
    inspectorHost.hide();
    RenderGraphCanvas& canvas = workspace.GetCanvas();
    QTest::keySequence(&canvas, QKeySequence(QKeySequence::SelectAll));
    const QStringList selected = canvas.GetSelectedNodes();
    canvas.resetTransform();
    canvas.centerOn(300, 150);
    const QPointF texture = canvas.GetNodePosition(QStringLiteral("texture"));
    const QPointF output = canvas.GetNodePosition(QStringLiteral("output"));
    const QPoint press = canvas.mapFromScene(texture + QPointF(30, 10));
    QTest::mousePress(canvas.viewport(), Qt::LeftButton, Qt::NoModifier, press);
    QTest::mouseMove(canvas.viewport(), press + QPoint(40, 20));
    QTest::mouseRelease(canvas.viewport(), Qt::LeftButton, Qt::NoModifier, press + QPoint(40, 20));
    CHECK(canvas.GetSelectedNodes() == selected);
    CHECK(canvas.GetNodePosition(QStringLiteral("texture")) == texture + QPointF(40, 20));
    CHECK(canvas.GetNodePosition(QStringLiteral("output")) == output + QPointF(40, 20));
    CHECK(workspace.GetDocument().GetRevision() == 1);
    QTimer::singleShot(0, &workspace, [&workspace, &canvas, selected]() {
        QMenu* menuOrNull = workspace.findChild<QMenu*>(QStringLiteral("renderGraphNodeMenu"));
        REQUIRE(menuOrNull != nullptr);
        CHECK(canvas.GetSelectedNodes() == selected);
        QAction* copy = menuOrNull->findChild<QAction*>(QStringLiteral("renderGraphCopyNodes"));
        REQUIRE(copy != nullptr);
        copy->trigger();
        menuOrNull->close();
    });
    const QPoint point = canvas.mapFromScene(canvas.GetNodePosition(QStringLiteral("output")) + QPointF(30, 10));
    QTest::mousePress(canvas.viewport(), Qt::RightButton, Qt::NoModifier, point);
    QTest::mouseRelease(canvas.viewport(), Qt::RightButton, Qt::NoModifier, point);
    QContextMenuEvent context(QContextMenuEvent::Mouse, point, canvas.viewport()->mapToGlobal(point));
    QCoreApplication::sendEvent(canvas.viewport(), &context);
    REQUIRE(workspace.PasteNodes(QPointF(100, 100)) == true);
    CHECK(canvas.GetSelectedNodes().size() == selected.size());
    CHECK(canvas.GetNodeCount() == 6);
}

TEST_CASE("Graph file context menu adds a configuration through the name dialog",
          "[editor][render-graph][clipboard][selection]")
{
    QTemporaryDir project;
    RendererWorkspace workspace({});
    OpenSelectionPackage(workspace, project);
    QTreeWidget* tree = workspace.findChild<QTreeWidget*>(QStringLiteral("renderGraphTree"));
    REQUIRE(tree != nullptr);
    QTreeWidgetItem* fileOrNull = nullptr;
    for (int32 i = 0; i < tree->topLevelItemCount(); ++i)
    {
        if (tree->topLevelItem(i)->data(0, Qt::UserRole).toString() == LIBRARY)
        {
            fileOrNull = tree->topLevelItem(i);
        }
    }
    REQUIRE(fileOrNull != nullptr);
    tree->setCurrentItem(fileOrNull);
    const QByteArray before = workspace.GetDocument().GetDraft(LIBRARY);
    QTimer::singleShot(0, &workspace, [&workspace]() {
        QMenu* menuOrNull = workspace.findChild<QMenu*>(QStringLiteral("renderGraphBackgroundMenu"));
        REQUIRE(menuOrNull != nullptr);
        QAction* create = menuOrNull->findChild<QAction*>(QStringLiteral("renderGraphAddConfiguration"));
        REQUIRE(create != nullptr);
        QTimer::singleShot(0, &workspace, [&workspace]() {
            QInputDialog* dialogOrNull = workspace.findChild<QInputDialog*>();
            REQUIRE(dialogOrNull != nullptr);
            dialogOrNull->setTextValue(QStringLiteral("Debug"));
            dialogOrNull->accept();
        });
        create->trigger();
        menuOrNull->close();
    });
    Q_EMIT tree->customContextMenuRequested(tree->visualItemRect(fileOrNull).center());
    CHECK(workspace.GetCanvas().GetFile() == LIBRARY);
    CHECK(workspace.GetCanvas().GetConfiguration() == QStringLiteral("Debug"));
    CHECK(workspace.GetCanvas().GetNodeCount() == 0);
    CHECK(workspace.GetDocument().GetRevision() == 1);
    workspace.Undo();
    CHECK(workspace.GetDocument().GetDraft(LIBRARY) == before);
}

TEST_CASE("Configuration deletion preserves complete history and publishes only on Save",
          "[editor][render-graph][configuration-delete]")
{
    QTemporaryDir project;
    const QString package = MakeSelectionPackage(project);
    RenderGraphDocument document;
    REQUIRE(document.Load(package, ROOT) == RenderGraphDocumentStatus::Ok);
    const QString alternate = QStringLiteral("Alternate");
    REQUIRE(document.AddConfiguration(ROOT, alternate) == RenderGraphDocumentStatus::Ok);
    const QByteArray original = document.GetDraft(ROOT);
    const QByteArray library = document.GetDraft(LIBRARY);
    const QByteArray saved = document.GetSaved(ROOT);
    const uint64 revision = document.GetRevision();
    QString error;
    SECTION("remove the populated default and choose a surviving default")
    {
        REQUIRE(document.RemoveConfiguration(ROOT, DEFAULT, error) == RenderGraphDocumentStatus::Ok);
        CHECK(document.GetHistoryNodeSelection().Configuration == alternate);
        QJsonObject graph;
        REQUIRE(document.GetGraph(ROOT, graph) == true);
        CHECK(graph.value(QStringLiteral("default")).toString() == alternate);
        CHECK(ReadConfiguration(document, ROOT, DEFAULT).isEmpty() == true);
    }
    SECTION("remove a nondefault without changing the default")
    {
        REQUIRE(document.RemoveConfiguration(ROOT, alternate, error) == RenderGraphDocumentStatus::Ok);
        QJsonObject graph;
        REQUIRE(document.GetGraph(ROOT, graph) == true);
        CHECK(graph.value(QStringLiteral("default")).toString() == DEFAULT);
        CHECK(ReadConfiguration(document, ROOT, alternate).isEmpty() == true);
    }
    CHECK(error.isEmpty() == true);
    CHECK(document.GetRevision() == revision + 1);
    CHECK(document.GetDraft(LIBRARY) == library);
    CHECK(document.GetSaved(ROOT) == saved);
    const QByteArray deleted = document.GetDraft(ROOT);
    REQUIRE(document.Undo() == true);
    CHECK(document.GetDraft(ROOT) == original);
    REQUIRE(document.Redo() == true);
    CHECK(document.GetDraft(ROOT) == deleted);
    QStringList savedFiles;
    REQUIRE(document.Save(savedFiles) == RenderGraphDocumentStatus::Ok);
    RenderGraphDocument reopened;
    REQUIRE(reopened.Load(package, ROOT) == RenderGraphDocumentStatus::Ok);
    CHECK(reopened.GetDraft(ROOT) == deleted);
    CHECK(reopened.GetDraft(LIBRARY) == library);
    REQUIRE(document.Undo() == true);
    REQUIRE(document.Save(savedFiles) == RenderGraphDocumentStatus::Ok);
    REQUIRE(reopened.Load(package, ROOT) == RenderGraphDocumentStatus::Ok);
    CHECK(reopened.GetDraft(ROOT) == original);
}

TEST_CASE("Configuration deletion rejects missing last and referenced configurations atomically",
          "[editor][render-graph][configuration-delete]")
{
    QTemporaryDir project;
    RenderGraphDocument document;
    REQUIRE(document.Load(MakeSelectionPackage(project), ROOT) == RenderGraphDocumentStatus::Ok);
    const QString alternate = QStringLiteral("Alternate");
    QString file = ROOT;
    QString configuration = DEFAULT;
    RenderGraphDocumentStatus expected = RenderGraphDocumentStatus::InvalidEdit;
    QString repair;
    SECTION("last configuration")
    {
        repair = QStringLiteral("Add another");
    }
    SECTION("missing configuration")
    {
        configuration = QStringLiteral("Missing");
        expected = RenderGraphDocumentStatus::NotFound;
    }
    SECTION("missing file")
    {
        file = QStringLiteral("missing.lurender.json");
        expected = RenderGraphDocumentStatus::NotFound;
    }
    SECTION("same-file reference")
    {
        REQUIRE(document.AddConfiguration(ROOT, alternate) == RenderGraphDocumentStatus::Ok);
        REQUIRE(document.AddNode(ROOT,
                                 alternate,
                                 {{QStringLiteral("id"), QStringLiteral("caller")},
                                  {QStringLiteral("kind"), QStringLiteral("Subgraph")},
                                  {QStringLiteral("asset"), ROOT},
                                  {QStringLiteral("configuration"), DEFAULT}}) == RenderGraphDocumentStatus::Ok);
        repair = ROOT + QLatin1Char('#') + alternate + QStringLiteral("/caller");
    }
    SECTION("other-file reference")
    {
        REQUIRE(document.AddConfiguration(ROOT, alternate) == RenderGraphDocumentStatus::Ok);
        REQUIRE(document.AddNode(LIBRARY,
                                 DEFAULT,
                                 {{QStringLiteral("id"), QStringLiteral("caller")},
                                  {QStringLiteral("kind"), QStringLiteral("Subgraph")},
                                  {QStringLiteral("asset"), ROOT},
                                  {QStringLiteral("configuration"), DEFAULT}}) == RenderGraphDocumentStatus::Ok);
        repair = LIBRARY + QLatin1Char('#') + DEFAULT + QStringLiteral("/caller");
    }
    const QByteArray original = document.GetDraft(ROOT);
    const QByteArray library = document.GetDraft(LIBRARY);
    const uint64 revision = document.GetRevision();
    const bool canUndo = document.CanUndo();
    QString error;
    CHECK(document.RemoveConfiguration(file, configuration, error) == expected);
    CHECK(error.isEmpty() == false);
    CHECK(error.contains(repair) == true);
    CHECK(document.GetDraft(ROOT) == original);
    CHECK(document.GetDraft(LIBRARY) == library);
    CHECK(document.GetRevision() == revision);
    CHECK(document.CanUndo() == canUndo);
}

TEST_CASE("Tree and canvas menus delete configurations with Properties hidden and restore selection",
          "[editor][render-graph][configuration-delete][selection]")
{
    QTemporaryDir project;
    RendererWorkspace workspace({});
    OpenSelectionPackage(workspace, project);
    const QString alternate = QStringLiteral("Alternate");
    REQUIRE(workspace.SelectNode(LIBRARY, DEFAULT, {}) == true);
    REQUIRE(workspace.CreateConfiguration(alternate) == true);
    REQUIRE(workspace.SelectNode(LIBRARY, DEFAULT, {}) == true);
    QWidget* properties = workspace.findChild<QWidget*>(QStringLiteral("renderGraphProperties"));
    REQUIRE(properties != nullptr);
    properties->hide();
    const QByteArray original = workspace.GetDocument().GetDraft(LIBRARY);
    const QByteArray root = workspace.GetDocument().GetDraft(ROOT);
    const uint64 revision = workspace.GetDocument().GetRevision();
    const auto deleteFromMenu = [&workspace]() {
        QMenu* menuOrNull = workspace.findChild<QMenu*>(QStringLiteral("renderGraphBackgroundMenu"));
        REQUIRE(menuOrNull != nullptr);
        QAction* remove = menuOrNull->findChild<QAction*>(QStringLiteral("renderGraphDeleteConfiguration"));
        REQUIRE(remove != nullptr);
        REQUIRE(remove->isEnabled() == true);
        menuOrNull->close();
        remove->trigger();
    };
    SECTION("source-tree menu")
    {
        QTreeWidget* tree = workspace.findChild<QTreeWidget*>(QStringLiteral("renderGraphTree"));
        REQUIRE(tree != nullptr);
        REQUIRE(tree->currentItem() != nullptr);
        QTimer::singleShot(0, &workspace, deleteFromMenu);
        Q_EMIT tree->customContextMenuRequested(tree->visualItemRect(tree->currentItem()).center());
    }
    SECTION("canvas menu")
    {
        RenderGraphCanvas& canvas = workspace.GetCanvas();
        QTimer::singleShot(0, &workspace, deleteFromMenu);
        const QPoint point = canvas.viewport()->rect().bottomRight() - QPoint(20, 20);
        QContextMenuEvent context(QContextMenuEvent::Mouse, point, canvas.viewport()->mapToGlobal(point));
        QCoreApplication::sendEvent(canvas.viewport(), &context);
    }
    SECTION("tree Delete shortcut")
    {
        QTreeWidget* tree = workspace.findChild<QTreeWidget*>(QStringLiteral("renderGraphTree"));
        REQUIRE(tree != nullptr);
        tree->setFocus();
        QCoreApplication::processEvents();
        QTest::keyClick(tree, Qt::Key_Delete);
    }
    CHECK(properties->isVisible() == false);
    CHECK(workspace.GetDocument().GetRevision() == revision + 1);
    CHECK(workspace.GetDocument().GetDraft(ROOT) == root);
    CHECK(workspace.GetCanvas().GetFile() == LIBRARY);
    CHECK(workspace.GetCanvas().GetConfiguration() == alternate);
    CHECK(workspace.GetCanvas().GetNodeCount() == 0);
    workspace.Undo();
    CHECK(workspace.GetDocument().GetDraft(LIBRARY) == original);
    CHECK(workspace.GetCanvas().GetConfiguration() == DEFAULT);
    CHECK(workspace.GetCanvas().GetNodeCount() == 3);
    CHECK(workspace.GetCanvas().GetSelectedNodes().isEmpty() == true);
    workspace.Redo();
    CHECK(workspace.GetCanvas().GetConfiguration() == alternate);
    REQUIRE(workspace.Save() == true);
    CHECK(workspace.GetDocument().IsDirty() == false);
    const uint64 beforeRejected = workspace.GetDocument().GetRevision();
    CHECK(workspace.RemoveSelectedConfiguration() == false);
    CHECK(workspace.GetStatusText().contains(QStringLiteral("last configuration")) == true);
    CHECK(workspace.GetDocument().GetRevision() == beforeRejected);
}

TEST_CASE("Configuration duplication copies the complete record in one history step",
          "[editor][render-graph][duplicate]")
{
    QTemporaryDir project;
    const QString package = MakeSelectionPackage(project);
    RenderGraphDocument document;
    REQUIRE(document.Load(package, ROOT) == RenderGraphDocumentStatus::Ok);
    const QString copy = QStringLiteral("DefaultCopy");
    const QByteArray original = document.GetDraft(ROOT);
    const QByteArray library = document.GetDraft(LIBRARY);
    QString error;
    REQUIRE(document.DuplicateConfiguration(ROOT, DEFAULT, copy, error) == RenderGraphDocumentStatus::Ok);
    CHECK(error.isEmpty() == true);
    CHECK(document.GetRevision() == 1);
    CHECK(document.GetHistoryNodeSelection().Configuration == copy);
    QJsonObject expected = ReadConfiguration(document, ROOT, DEFAULT);
    expected.insert(QStringLiteral("id"), copy);
    CHECK(ReadConfiguration(document, ROOT, copy) == expected);
    QJsonObject graph;
    REQUIRE(document.GetGraph(ROOT, graph) == true);
    CHECK(graph.value(QStringLiteral("default")).toString() == DEFAULT);
    CHECK(document.GetDraft(LIBRARY) == library);
    const QByteArray duplicated = document.GetDraft(ROOT);
    REQUIRE(document.Undo() == true);
    CHECK(document.GetDraft(ROOT) == original);
    REQUIRE(document.Redo() == true);
    CHECK(document.GetDraft(ROOT) == duplicated);
    QStringList saved;
    REQUIRE(document.Save(saved) == RenderGraphDocumentStatus::Ok);
    RenderGraphDocument reopened;
    REQUIRE(reopened.Load(package, ROOT) == RenderGraphDocumentStatus::Ok);
    CHECK(reopened.GetDraft(ROOT) == duplicated);
}

TEST_CASE("Configuration duplication rejects invalid requests without changing the draft",
          "[editor][render-graph][duplicate]")
{
    QTemporaryDir project;
    RenderGraphDocument document;
    REQUIRE(document.Load(MakeSelectionPackage(project), ROOT) == RenderGraphDocumentStatus::Ok);
    QString file = ROOT;
    QString configuration = DEFAULT;
    QString name = QStringLiteral("Copy");
    RenderGraphDocumentStatus expected = RenderGraphDocumentStatus::InvalidEdit;
    SECTION("existing name")
    {
        name = DEFAULT;
    }
    SECTION("invalid name")
    {
        name = QStringLiteral("bad name");
    }
    SECTION("missing configuration")
    {
        configuration = QStringLiteral("Missing");
        expected = RenderGraphDocumentStatus::NotFound;
    }
    SECTION("missing file")
    {
        file = QStringLiteral("missing.lurender.json");
        expected = RenderGraphDocumentStatus::NotFound;
    }
    SECTION("full file")
    {
        for (int32 i = 1; i < RenderGraphDocument::MAX_CONFIGURATIONS; ++i)
        {
            REQUIRE(document.AddConfiguration(ROOT, QStringLiteral("Configuration") + QString::number(i)) ==
                    RenderGraphDocumentStatus::Ok);
        }
        expected = RenderGraphDocumentStatus::Capacity;
    }
    const QByteArray before = document.GetDraft(ROOT);
    const uint64 revision = document.GetRevision();
    QString error;
    CHECK(document.DuplicateConfiguration(file, configuration, name, error) == expected);
    CHECK(error.isEmpty() == false);
    CHECK(document.GetDraft(ROOT) == before);
    CHECK(document.GetRevision() == revision);
}

TEST_CASE("Graph duplication copies every configuration into a new package file", "[editor][render-graph][duplicate]")
{
    QTemporaryDir project;
    const QString package = MakeSelectionPackage(project);
    RenderGraphDocument document;
    REQUIRE(document.Load(package, ROOT) == RenderGraphDocumentStatus::Ok);
    const QString alternate = QStringLiteral("Alternate");
    REQUIRE(document.AddConfiguration(LIBRARY, alternate) == RenderGraphDocumentStatus::Ok);
    // A same-file call must follow the copy; a call into another file keeps its target.
    REQUIRE(document.AddNode(LIBRARY,
                             alternate,
                             {{QStringLiteral("id"), QStringLiteral("self")},
                              {QStringLiteral("kind"), QStringLiteral("Subgraph")},
                              {QStringLiteral("asset"), LIBRARY},
                              {QStringLiteral("configuration"), DEFAULT}}) == RenderGraphDocumentStatus::Ok);
    REQUIRE(document.AddNode(LIBRARY,
                             alternate,
                             {{QStringLiteral("id"), QStringLiteral("other")},
                              {QStringLiteral("kind"), QStringLiteral("Subgraph")},
                              {QStringLiteral("asset"), ROOT},
                              {QStringLiteral("configuration"), DEFAULT}}) == RenderGraphDocumentStatus::Ok);
    const QByteArray root = document.GetDraft(ROOT);
    const QByteArray library = document.GetDraft(LIBRARY);
    const uint64 revision = document.GetRevision();
    const QString copy = QStringLiteral("Variant.lurender.json");
    QString asset;
    QString error;
    REQUIRE(document.DuplicateGraph(LIBRARY, QStringLiteral("Variant"), asset, error) == RenderGraphDocumentStatus::Ok);
    CHECK(asset == copy);
    CHECK(error.isEmpty() == true);
    CHECK(document.GetRevision() == revision + 1);
    CHECK(document.GetFiles().contains(copy) == true);
    CHECK(document.GetDraft(ROOT) == root);
    CHECK(document.GetDraft(LIBRARY) == library);
    CHECK(document.GetHistoryNodeSelection().File == copy);
    QJsonObject source;
    QJsonObject duplicate;
    REQUIRE(document.GetGraph(LIBRARY, source) == true);
    REQUIRE(document.GetGraph(copy, duplicate) == true);
    CHECK(duplicate.value(QStringLiteral("id")).toString() == QStringLiteral("Variant"));
    CHECK(duplicate.value(QStringLiteral("default")) == source.value(QStringLiteral("default")));
    CHECK(duplicate.value(QStringLiteral("configurations")).toArray().size() == 2);
    CHECK(ReadConfiguration(document, copy, DEFAULT) == ReadConfiguration(document, LIBRARY, DEFAULT));
    const QJsonArray nodes = ReadConfiguration(document, copy, alternate).value(QStringLiteral("nodes")).toArray();
    REQUIRE(nodes.size() == 2);
    CHECK(nodes.at(0).toObject().value(QStringLiteral("asset")).toString() == copy);
    CHECK(nodes.at(1).toObject().value(QStringLiteral("asset")).toString() == ROOT);
    const QByteArray duplicated = document.GetDraft(copy);
    REQUIRE(document.Undo() == true);
    CHECK(document.GetFiles().contains(copy) == false);
    REQUIRE(document.Redo() == true);
    CHECK(document.GetDraft(copy) == duplicated);
    QStringList saved;
    REQUIRE(document.Save(saved) == RenderGraphDocumentStatus::Ok);
    CHECK(QFileInfo::exists(QDir(package).filePath(copy)) == true);
    RenderGraphDocument reopened;
    REQUIRE(reopened.Load(package, ROOT) == RenderGraphDocumentStatus::Ok);
    CHECK(reopened.GetDraft(copy) == duplicated);
}

TEST_CASE("Graph duplication rejects used names and missing files without changing the draft",
          "[editor][render-graph][duplicate]")
{
    QTemporaryDir project;
    RenderGraphDocument document;
    REQUIRE(document.Load(MakeSelectionPackage(project), ROOT) == RenderGraphDocumentStatus::Ok);
    QString file = LIBRARY;
    QString name;
    RenderGraphDocumentStatus expected = RenderGraphDocumentStatus::InvalidEdit;
    SECTION("existing file")
    {
        name = QStringLiteral("library");
        expected = RenderGraphDocumentStatus::Conflict;
    }
    SECTION("existing file with different case")
    {
        name = QStringLiteral("Library");
        expected = RenderGraphDocumentStatus::Conflict;
    }
    SECTION("existing graph id")
    {
        // Give the library an id that no file name uses, so only the id can collide.
        QJsonObject graph;
        REQUIRE(document.GetGraph(LIBRARY, graph) == true);
        graph.insert(QStringLiteral("id"), QStringLiteral("Shared"));
        REQUIRE(document.SetText(LIBRARY, EncodeCanonicalJson(graph)) == RenderGraphDocumentStatus::Ok);
        name = QStringLiteral("Shared");
    }
    SECTION("invalid name")
    {
        name = QStringLiteral("bad name");
    }
    SECTION("missing file")
    {
        file = QStringLiteral("missing.lurender.json");
        name = QStringLiteral("Variant");
        expected = RenderGraphDocumentStatus::NotFound;
    }
    const QStringList files = document.GetFiles();
    const uint64 revision = document.GetRevision();
    const bool canUndo = document.CanUndo();
    QString asset = QStringLiteral("preserved");
    QString error;
    CHECK(document.DuplicateGraph(file, name, asset, error) == expected);
    CHECK(error.isEmpty() == false);
    CHECK(asset == QStringLiteral("preserved"));
    CHECK(document.GetFiles() == files);
    CHECK(document.GetRevision() == revision);
    CHECK(document.CanUndo() == canUndo);
}

TEST_CASE("Canvas menu duplicates the selected configuration and graph through name dialogs",
          "[editor][render-graph][duplicate][selection]")
{
    QTemporaryDir project;
    RendererWorkspace workspace({});
    OpenSelectionPackage(workspace, project);
    REQUIRE(workspace.SelectNode(LIBRARY, DEFAULT, {}) == true);
    const QByteArray library = workspace.GetDocument().GetDraft(LIBRARY);
    const auto triggerFromMenu = [&workspace](const QString& action, const QString& expectedName) {
        QTimer::singleShot(0, &workspace, [&workspace, action, expectedName]() {
            QMenu* menuOrNull = workspace.findChild<QMenu*>(QStringLiteral("renderGraphBackgroundMenu"));
            REQUIRE(menuOrNull != nullptr);
            QAction* duplicateOrNull = menuOrNull->findChild<QAction*>(action);
            REQUIRE(duplicateOrNull != nullptr);
            REQUIRE(duplicateOrNull->isEnabled() == true);
            QTimer::singleShot(0, &workspace, [&workspace, expectedName]() {
                QInputDialog* dialogOrNull = workspace.findChild<QInputDialog*>();
                REQUIRE(dialogOrNull != nullptr);
                CHECK(dialogOrNull->textValue() == expectedName);
                dialogOrNull->accept();
            });
            menuOrNull->close();
            duplicateOrNull->trigger();
        });
        RenderGraphCanvas& canvas = workspace.GetCanvas();
        const QPoint point = canvas.viewport()->rect().bottomRight() - QPoint(20, 20);
        QContextMenuEvent context(QContextMenuEvent::Mouse, point, canvas.viewport()->mapToGlobal(point));
        QCoreApplication::sendEvent(canvas.viewport(), &context);
    };
    SECTION("configuration")
    {
        triggerFromMenu(QStringLiteral("renderGraphDuplicateConfiguration"), QStringLiteral("DefaultCopy"));
        CHECK(workspace.GetCanvas().GetFile() == LIBRARY);
        CHECK(workspace.GetCanvas().GetConfiguration() == QStringLiteral("DefaultCopy"));
        CHECK(workspace.GetCanvas().GetNodeCount() == 3);
        CHECK(workspace.GetDocument().GetRevision() == 1);
        workspace.Undo();
        CHECK(workspace.GetDocument().GetDraft(LIBRARY) == library);
        CHECK(workspace.GetCanvas().GetConfiguration() == DEFAULT);
    }
    SECTION("graph")
    {
        const QString copy = QStringLiteral("MainCopy.lurender.json");
        triggerFromMenu(QStringLiteral("renderGraphDuplicateGraph"), QStringLiteral("MainCopy"));
        CHECK(workspace.GetCanvas().GetFile() == copy);
        CHECK(workspace.GetCanvas().GetConfiguration() == DEFAULT);
        CHECK(workspace.GetCanvas().GetNodeCount() == 3);
        CHECK(workspace.GetDocument().GetRevision() == 1);
        CHECK(workspace.GetDocument().GetDraft(LIBRARY) == library);
        workspace.Undo();
        CHECK(workspace.GetDocument().GetFiles().contains(copy) == false);
        CHECK(workspace.GetCanvas().GetFile() == LIBRARY);
    }
}

TEST_CASE("Source tree configuration rows offer Duplicate Configuration instead of Duplicate Graph",
          "[editor][render-graph][duplicate][selection]")
{
    QTemporaryDir project;
    RendererWorkspace workspace({});
    OpenSelectionPackage(workspace, project);
    QTreeWidget* tree = workspace.findChild<QTreeWidget*>(QStringLiteral("renderGraphTree"));
    REQUIRE(tree != nullptr);
    QTreeWidgetItem* fileOrNull = nullptr;
    for (int32 i = 0; i < tree->topLevelItemCount(); ++i)
    {
        if (tree->topLevelItem(i)->data(0, Qt::UserRole).toString() == LIBRARY)
        {
            fileOrNull = tree->topLevelItem(i);
        }
    }
    REQUIRE(fileOrNull != nullptr);
    QTreeWidgetItem* configurationOrNull = nullptr;
    for (int32 i = 0; i < fileOrNull->childCount(); ++i)
    {
        if (fileOrNull->child(i)->data(0, Qt::UserRole + 1).toString() == DEFAULT)
        {
            configurationOrNull = fileOrNull->child(i);
        }
    }
    REQUIRE(configurationOrNull != nullptr);
    tree->expandAll();
    const QByteArray library = workspace.GetDocument().GetDraft(LIBRARY);
    SECTION("graph file row")
    {
        bool hasDuplicateGraph = false;
        bool hasDuplicateSelectedConfiguration = true;
        QTimer::singleShot(0, &workspace, [&workspace, &hasDuplicateGraph, &hasDuplicateSelectedConfiguration]() {
            QMenu* menuOrNull = workspace.findChild<QMenu*>(QStringLiteral("renderGraphBackgroundMenu"));
            REQUIRE(menuOrNull != nullptr);
            hasDuplicateGraph = menuOrNull->findChild<QAction*>(QStringLiteral("renderGraphDuplicateGraph")) != nullptr;
            hasDuplicateSelectedConfiguration =
                menuOrNull->findChild<QAction*>(QStringLiteral("renderGraphDuplicateSelectedConfiguration")) != nullptr;
            menuOrNull->close();
        });
        Q_EMIT tree->customContextMenuRequested(tree->visualItemRect(fileOrNull).center());
        CHECK(hasDuplicateGraph == true);
        CHECK(hasDuplicateSelectedConfiguration == false);
    }
    SECTION("configuration row")
    {
        bool hasDuplicateGraph = true;
        QString label;
        QTimer::singleShot(0, &workspace, [&workspace, &hasDuplicateGraph, &label]() {
            QMenu* menuOrNull = workspace.findChild<QMenu*>(QStringLiteral("renderGraphBackgroundMenu"));
            REQUIRE(menuOrNull != nullptr);
            hasDuplicateGraph = menuOrNull->findChild<QAction*>(QStringLiteral("renderGraphDuplicateGraph")) != nullptr;
            QAction* duplicateOrNull =
                menuOrNull->findChild<QAction*>(QStringLiteral("renderGraphDuplicateSelectedConfiguration"));
            REQUIRE(duplicateOrNull != nullptr);
            REQUIRE(duplicateOrNull->isEnabled() == true);
            label = duplicateOrNull->text();
            QTimer::singleShot(0, &workspace, [&workspace]() {
                QInputDialog* dialogOrNull = workspace.findChild<QInputDialog*>();
                REQUIRE(dialogOrNull != nullptr);
                CHECK(dialogOrNull->textValue() == QStringLiteral("DefaultCopy"));
                dialogOrNull->accept();
            });
            menuOrNull->close();
            duplicateOrNull->trigger();
        });
        Q_EMIT tree->customContextMenuRequested(tree->visualItemRect(configurationOrNull).center());
        CHECK(hasDuplicateGraph == false);
        CHECK(label == QStringLiteral("Duplicate Configuration..."));
        CHECK(workspace.GetCanvas().GetFile() == LIBRARY);
        CHECK(workspace.GetCanvas().GetConfiguration() == QStringLiteral("DefaultCopy"));
        CHECK(workspace.GetCanvas().GetNodeCount() == 3);
        CHECK(workspace.GetDocument().GetRevision() == 1);
        workspace.Undo();
        CHECK(workspace.GetDocument().GetDraft(LIBRARY) == library);
    }
}

TEST_CASE("graph connections highlight selection and port hover without editing the draft",
          "[editor][render-graph][usability]")
{
    QTemporaryDir project;
    RendererWorkspace workspace({});
    OpenSelectionPackage(workspace, project);
    RenderGraphCanvas& canvas = workspace.GetCanvas();
    canvas.resetTransform();
    canvas.centerOn(200, 150);
    QGraphicsPathItem* outputWireOrNull = nullptr;
    QGraphicsPathItem* cameraWireOrNull = nullptr;
    for (QGraphicsItem* item : canvas.scene()->items())
    {
        QGraphicsPathItem* pathOrNull = qgraphicsitem_cast<QGraphicsPathItem*>(item);
        if (pathOrNull == nullptr)
        {
            continue;
        }
        if (pathOrNull->toolTip().contains(QStringLiteral("output.texture")) == true)
        {
            outputWireOrNull = pathOrNull;
        }
        if (pathOrNull->toolTip().contains(QStringLiteral("camera.target")) == true)
        {
            cameraWireOrNull = pathOrNull;
        }
    }
    REQUIRE(outputWireOrNull != nullptr);
    REQUIRE(cameraWireOrNull != nullptr);
    const uint64 revision = workspace.GetDocument().GetRevision();
    const QByteArray draft = workspace.GetDocument().GetDraft(ROOT);
    const QPen original = outputWireOrNull->pen();
    const float64 cameraOpacity = cameraWireOrNull->opacity();
    canvas.SelectNode(QStringLiteral("output"));
    CHECK(outputWireOrNull->pen().widthF() > original.widthF());
    CHECK(outputWireOrNull->pen().color() != original.color());
    CHECK(cameraWireOrNull->opacity() < cameraOpacity);
    SendTestMouseMove(*canvas.viewport(),
                      canvas.mapFromScene(canvas.GetPortPosition(QStringLiteral("texture.texture"), true)));
    CHECK(cameraWireOrNull->pen().color() == outputWireOrNull->pen().color());
    CHECK(cameraWireOrNull->opacity() == 1);
    QEvent leave(QEvent::Leave);
    QApplication::sendEvent(canvas.viewport(), &leave);
    CHECK(cameraWireOrNull->opacity() < cameraOpacity);
    canvas.SelectNode({});
    CHECK(outputWireOrNull->pen().color() == original.color());
    CHECK(cameraWireOrNull->opacity() == cameraOpacity);
    REQUIRE(workspace.SelectNode(ROOT, DEFAULT, QStringLiteral("output")) == true);
    canvas.Rebuild();
    CHECK(canvas.GetSelectedNodes() == QStringList{QStringLiteral("output")});
    CHECK(workspace.GetDocument().GetRevision() == revision);
    CHECK(workspace.GetDocument().GetDraft(ROOT) == draft);
    CHECK(workspace.CanUndo() == false);
}

TEST_CASE("graph sources collapse and restore width without changing selection", "[editor][render-graph][usability]")
{
    QSettings().remove(QStringLiteral("renderGraph/splitterState"));
    QSettings().remove(QStringLiteral("renderGraph/sourcesVisible"));
    QTemporaryDir project;
    RendererWorkspace workspace({});
    OpenSelectionPackage(workspace, project);
    QPushButton* sources = workspace.findChild<QPushButton*>(QStringLiteral("renderGraphToggleSources"));
    QSplitter* splitter = workspace.findChild<QSplitter*>(QStringLiteral("renderGraphSplitter"));
    QTreeWidget* tree = workspace.findChild<QTreeWidget*>(QStringLiteral("renderGraphTree"));
    REQUIRE(sources != nullptr);
    REQUIRE(splitter != nullptr);
    REQUIRE(tree != nullptr);
    REQUIRE(workspace.SelectNode(ROOT, DEFAULT, QStringLiteral("output")) == true);
    const QString selection = workspace.GetSelection();
    const uint64 revision = workspace.GetDocument().GetRevision();
    const int32 before = workspace.GetCanvas().width();
    const int32 treeWidth = tree->width();
    sources->click();
    QApplication::processEvents();
    CHECK(tree->isVisible() == false);
    CHECK(workspace.GetCanvas().width() > before);
    workspace.SetChromeVisible(false);
    workspace.SetChromeVisible(true);
    CHECK(tree->isVisible() == false);
    sources->click();
    QApplication::processEvents();
    CHECK(tree->isVisible() == true);
    CHECK(tree->width() == treeWidth);
    CHECK(workspace.GetSelection() == selection);
    CHECK(workspace.GetDocument().GetRevision() == revision);
    sources->click();
    RendererWorkspace reopened({});
    QPushButton* restored = reopened.findChild<QPushButton*>(QStringLiteral("renderGraphToggleSources"));
    REQUIRE(restored != nullptr);
    CHECK(restored->isChecked() == false);
    QSettings().remove(QStringLiteral("renderGraph/splitterState"));
    QSettings().remove(QStringLiteral("renderGraph/sourcesVisible"));
}

TEST_CASE("The view modes are a segmented control in the document header and follow the views",
          "[editor][render-graph][usability]")
{
    QTemporaryDir project;
    RendererWorkspace workspace({});
    OpenSelectionPackage(workspace, project);
    QTabWidget* views = workspace.findChild<QTabWidget*>(QStringLiteral("renderGraphViews"));
    QWidget* modes = workspace.findChild<QWidget*>(QStringLiteral("renderGraphModes"));
    REQUIRE(views != nullptr);
    REQUIRE(modes != nullptr);
    CHECK(modes->isVisible() == true);
    // The small bar under the document is gone; the header carries one button per view.
    const QList<QTabBar*> tabBars = views->findChildren<QTabBar*>(QString(), Qt::FindDirectChildrenOnly);
    REQUIRE(tabBars.size() == 1);
    CHECK(tabBars.first()->isVisible() == false);
    const QList<QPushButton*> buttons = modes->findChildren<QPushButton*>();
    REQUIRE(buttons.size() == views->count());
    for (int index = 0; index < views->count(); ++index)
    {
        CHECK(modes->findChild<QPushButton*>(QStringLiteral("renderGraphMode%1").arg(views->tabText(index))) !=
              nullptr);
    }
    QPushButton* canvas = modes->findChild<QPushButton*>(QStringLiteral("renderGraphModeCanvas"));
    QPushButton* source = modes->findChild<QPushButton*>(QStringLiteral("renderGraphModeSource"));
    REQUIRE(canvas != nullptr);
    REQUIRE(source != nullptr);
    CHECK(canvas->isChecked() == true);
    CHECK(source->isChecked() == false);
    source->click();
    CHECK(views->currentWidget() == views->widget(1));
    CHECK(views->currentIndex() == 1);
    CHECK(source->isChecked() == true);
    CHECK(canvas->isChecked() == false);
    // A view changed by the program, such as jumping to a diagnostic's source, moves the highlight too.
    views->setCurrentIndex(0);
    CHECK(canvas->isChecked() == true);
    CHECK(source->isChecked() == false);
    // Clicking the shown view keeps it shown.
    canvas->click();
    CHECK(views->currentIndex() == 0);
    CHECK(canvas->isChecked() == true);
}

TEST_CASE("The outline lists configurations and opens only the displayed one, and steps aside in the Source view",
          "[editor][render-graph][usability]")
{
    QSettings().remove(QStringLiteral("renderGraph/splitterState"));
    QSettings().remove(QStringLiteral("renderGraph/sourcesVisible"));
    QTemporaryDir project;
    RendererWorkspace workspace({});
    OpenSelectionPackage(workspace, project);
    QPushButton* sources = workspace.findChild<QPushButton*>(QStringLiteral("renderGraphToggleSources"));
    QTreeWidget* tree = workspace.findChild<QTreeWidget*>(QStringLiteral("renderGraphTree"));
    QTabWidget* views = workspace.findChild<QTabWidget*>(QStringLiteral("renderGraphViews"));
    REQUIRE(sources != nullptr);
    REQUIRE(tree != nullptr);
    REQUIRE(views != nullptr);
    REQUIRE(workspace.SelectNode(ROOT, DEFAULT, QStringLiteral("output")) == true);
    QApplication::processEvents();
    CHECK(sources->text() == QStringLiteral("Outline"));
    CHECK(tree->headerItem()->text(0) == QStringLiteral("Outline"));
    // Every file lists its configurations; only the displayed configuration of the displayed file is open.
    int displayedCount = 0;
    for (int fileIndex = 0; fileIndex < tree->topLevelItemCount(); ++fileIndex)
    {
        QTreeWidgetItem* file = tree->topLevelItem(fileIndex);
        CHECK(file->isExpanded() == true);
        const bool isDisplayedFile = file->text(0) == ROOT;
        for (int index = 0; index < file->childCount(); ++index)
        {
            QTreeWidgetItem* configuration = file->child(index);
            const bool isDisplayed = isDisplayedFile == true && configuration->text(0) == QLatin1Char('#') + DEFAULT;
            INFO(configuration->text(0).toStdString());
            CHECK(configuration->isExpanded() == isDisplayed);
            displayedCount += isDisplayed == true ? 1 : 0;
        }
    }
    CHECK(displayedCount == 1);

    // The Source view hides the outline without changing the saved choice, and the Canvas brings it back.
    REQUIRE(tree->isVisible() == true);
    views->setCurrentIndex(1);
    QApplication::processEvents();
    CHECK(tree->isVisible() == false);
    CHECK(sources->isChecked() == false);
    CHECK(QSettings().value(QStringLiteral("renderGraph/sourcesVisible"), true).toBool() == true);
    views->setCurrentIndex(0);
    QApplication::processEvents();
    CHECK(tree->isVisible() == true);
    CHECK(sources->isChecked() == true);

    // Opening it by hand in the Source view is the user's answer: leaving that view changes nothing.
    views->setCurrentIndex(1);
    QApplication::processEvents();
    sources->click();
    QApplication::processEvents();
    CHECK(tree->isVisible() == true);
    views->setCurrentIndex(0);
    QApplication::processEvents();
    CHECK(tree->isVisible() == true);
    QSettings().remove(QStringLiteral("renderGraph/splitterState"));
    QSettings().remove(QStringLiteral("renderGraph/sourcesVisible"));
}

TEST_CASE("Properties keeps selected fields and long graph settings within narrow panels",
          "[editor][render-graph][usability]")
{
    QTemporaryDir project;
    const QString package = MakeSelectionPackage(project);
    QFile manifest(QDir(package).filePath(QStringLiteral("main.lushader.json")));
    REQUIRE(manifest.open(QIODevice::WriteOnly) == true);
    REQUIRE(manifest.write(R"json({"version":1,"id":"Build","profiles":["metal"],"settings":[
      {"id":"DISTANCE","label":"Maximum neighbour distance (world units)","type":"Float32",
       "minimum":0,"maximum":1000,"value":0.25}],"programs":[],"schemas":[]})json") > 0);
    manifest.close();
    RendererWorkspace workspace({});
    workspace.SetProject(project.path(), 1);
    REQUIRE(workspace.OpenGraph(QDir(package).filePath(ROOT)) == true);
    workspace.SetLivePreview(false);
    QWidget properties;
    QScrollArea* inspector = qobject_cast<QScrollArea*>(workspace.TakeInspectorPanel(&properties));
    REQUIRE(inspector != nullptr);
    QVBoxLayout* layout = new QVBoxLayout(&properties);
    layout->addWidget(inspector);
    inspector->show();
    REQUIRE(workspace.SelectNode(ROOT, DEFAULT, QStringLiteral("output")) == true);
    properties.resize(320, 700);
    properties.show();
    QApplication::processEvents();
    QLineEdit* name = inspector->findChild<QLineEdit*>(QStringLiteral("renderGraphNodeName"));
    QToolButton* section = inspector->findChild<QToolButton*>(QStringLiteral("renderGraphToggleSettings"));
    REQUIRE(name != nullptr);
    REQUIRE(section != nullptr);
    CHECK(section->isChecked() == false);
    CHECK(name->mapTo(inspector->widget(), QPoint()).y() < section->mapTo(inspector->widget(), QPoint()).y());
    section->click();
    QApplication::processEvents();
    CHECK(inspector->horizontalScrollBar()->maximum() == 0);
    QDoubleSpinBox* distance = inspector->findChild<QDoubleSpinBox*>(QStringLiteral("renderGraphSetting_DISTANCE"));
    REQUIRE(distance != nullptr);
    CHECK(distance->isVisible() == true);
    CHECK(distance->mapTo(inspector->widget(), QPoint()).x() + distance->width() <= inspector->widget()->width());
    QLabel* settingLabelOrNull = nullptr;
    for (QLabel* label : inspector->findChildren<QLabel*>())
    {
        if (label->text() == QStringLiteral("Maximum neighbour distance (world units)"))
        {
            settingLabelOrNull = label;
        }
    }
    REQUIRE(settingLabelOrNull != nullptr);
    for (int32 width : {280, 320, 420})
    {
        properties.resize(width, 700);
        QApplication::processEvents();
        CHECK(inspector->horizontalScrollBar()->maximum() == 0);
        CHECK(settingLabelOrNull->isVisible() == true);
        CHECK(settingLabelOrNull->width() > 0);
        CHECK(settingLabelOrNull->mapTo(inspector->widget(), QPoint()).x() + settingLabelOrNull->width() <=
              inspector->widget()->width());
        for (QLabel* label : inspector->findChildren<QLabel*>())
        {
            if (label->isVisible() == true && label->wordWrap() == false)
            {
                INFO(label->text().toStdString());
                CHECK(label->width() >= label->fontMetrics().horizontalAdvance(label->text()));
                CHECK(label->mapTo(inspector->viewport(), QPoint()).x() >= 0);
            }
        }
    }
    properties.resize(320, 700);
    QApplication::processEvents();
    const QString capture = qEnvironmentVariable("LUDUS_EDITOR_GRAPH_USABILITY_CAPTURE");
    if (capture.isEmpty() == false)
    {
        REQUIRE(properties.grab().save(capture + QStringLiteral("-properties.png")) == true);
    }
    distance->setValue(0.5);
    Q_EMIT distance->editingFinished();
    CHECK(workspace.CanUndo() == true);
    CHECK(workspace.GetDocument().GetDraft(QStringLiteral("main.lushader.json")).contains("0.5") == true);
    workspace.Undo();
    CHECK(workspace.GetDocument().GetDraft(QStringLiteral("main.lushader.json")).contains("0.25") == true);
    for (const QString& node : {QStringLiteral("texture"), QStringLiteral("camera")})
    {
        REQUIRE(workspace.SelectNode(ROOT, DEFAULT, node) == true);
        for (int32 width : {280, 320, 420})
        {
            properties.resize(width, 700);
            QApplication::processEvents();
            INFO(node.toStdString());
            CHECK(inspector->horizontalScrollBar()->maximum() == 0);
        }
    }
}

TEST_CASE("canvas menus keep node actions out of background and graph actions out of nodes",
          "[editor][render-graph][usability]")
{
    QTemporaryDir project;
    RendererWorkspace workspace({});
    OpenSelectionPackage(workspace, project);
    REQUIRE(workspace.SelectNode(ROOT, DEFAULT, QStringLiteral("output")) == true);
    RenderGraphCanvas& canvas = workspace.GetCanvas();
    for (bool isNode : {false, true})
    {
        QTimer::singleShot(0, &workspace, [isNode]() {
            QMenu* menuOrNull = qobject_cast<QMenu*>(QApplication::activePopupWidget());
            REQUIRE(menuOrNull != nullptr);
            CHECK((menuOrNull->findChild<QAction*>(QStringLiteral("renderGraphEditNodeAction")) != nullptr) == isNode);
            CHECK((menuOrNull->findChild<QAction*>(QStringLiteral("renderGraphRemoveNodeAction")) != nullptr) ==
                  isNode);
            CHECK((menuOrNull->findChild<QAction*>(QStringLiteral("renderGraphQuickAddAction")) == nullptr) == isNode);
            CHECK((menuOrNull->findChild<QMenu*>(QStringLiteral("renderGraphConfigurationsMenu")) == nullptr) ==
                  isNode);
            CHECK((menuOrNull->findChild<QAction*>(QStringLiteral("renderGraphEditInterfaceAction")) == nullptr) ==
                  isNode);
            menuOrNull->close();
        });
        const QPoint point =
            isNode == true ? canvas.mapFromScene(canvas.GetNodePosition(QStringLiteral("output")) + QPointF(30, 10))
                           : canvas.viewport()->rect().bottomRight();
        QContextMenuEvent context(QContextMenuEvent::Mouse, point, canvas.viewport()->mapToGlobal(point));
        QApplication::sendEvent(canvas.viewport(), &context);
    }
    CHECK(canvas.GetSelectedNodes() == QStringList{QStringLiteral("output")});
    CHECK(workspace.GetDocument().GetRevision() == 0);
}
