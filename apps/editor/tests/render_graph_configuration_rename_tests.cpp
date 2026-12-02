#include "widget_fixture.h"

#include "internal/render_graph_light_transport.h"
#include "internal/renderer_workspace.h"

#include <catch2/catch_test_macros.hpp>

#include <QAction>
#include <QApplication>
#include <QContextMenuEvent>
#include <QDir>
#include <QFile>
#include <QInputDialog>
#include <QJsonDocument>
#include <QMenu>
#include <QTemporaryDir>
#include <QTimer>
#include <QTreeWidget>

using namespace ludus::editor;
using namespace ludus::foundation;
namespace
{
const QString ROOT = QStringLiteral("main.lurender.json");
const QString LIBRARY = QStringLiteral("library.lurender.json");
const QString DEFAULT = QStringLiteral("Default");
const QString GEOMETRIC = QStringLiteral("Geometric");
const QString DIFFRACTED = QStringLiteral("Diffracted");
const QString OTHER = QStringLiteral("Other");

void WriteGraph(const QString& path, const QByteArray& source)
{
    const QByteArray canonical = EncodeCanonicalJson(QJsonDocument::fromJson(source).object());
    QFile file(path);
    REQUIRE(file.open(QIODevice::WriteOnly) == true);
    REQUIRE(file.write(canonical) == canonical.size());
}

/// A root graph with render modes and Subgraph calls into the library, and a library whose
/// Default configuration calls its own Other configuration.
QString MakeRenamePackage(const QTemporaryDir& project)
{
    const QString package = QDir(project.path()).filePath(QStringLiteral("graphs"));
    REQUIRE(QDir().mkpath(package) == true);
    const QByteArray root = R"({"version":1,"id":"Main","default":"Default",
        "light_transport":{"rgb":"Geometric","wave":"Diffracted"},"configurations":[
        {"id":"Default","inputs":[],"outputs":[],"nodes":[
            {"id":"shading","kind":"Subgraph","asset":"library.lurender.json","configuration":"Other"}],"edges":[]},
        {"id":"Geometric","inputs":[],"outputs":[],"nodes":[
            {"id":"base","kind":"Subgraph","asset":"library.lurender.json","configuration":"Default"}],"edges":[]},
        {"id":"Diffracted","inputs":[],"outputs":[],"nodes":[],"edges":[]}]})";
    const QByteArray library = R"({"version":1,"id":"Library","default":"Default","configurations":[
        {"id":"Default","inputs":[],"outputs":[],"nodes":[
            {"id":"inner","kind":"Subgraph","asset":"library.lurender.json","configuration":"Other"}],"edges":[]},
        {"id":"Other","inputs":[],"outputs":[],"nodes":[],"edges":[]}]})";
    WriteGraph(QDir(package).filePath(ROOT), root);
    WriteGraph(QDir(package).filePath(LIBRARY), library);
    return package;
}

QJsonObject ReadGraph(const RenderGraphDocument& document, const QString& file)
{
    QJsonObject graph;
    REQUIRE(document.GetGraph(file, graph) == true);
    return graph;
}

/// The configuration a Subgraph node calls, or an empty string when the node is missing.
// File, configuration and node identities, as RenderGraphDocument names them.
// NOLINTBEGIN(bugprone-easily-swappable-parameters)
QString
ReadCall(const RenderGraphDocument& document, const QString& file, const QString& configuration, const QString& node)
// NOLINTEND(bugprone-easily-swappable-parameters)
{
    for (const QJsonValueConstRef value : ReadGraph(document, file).value(QStringLiteral("configurations")).toArray())
    {
        const QJsonObject record = value.toObject();
        if (record.value(QStringLiteral("id")).toString() != configuration)
        {
            continue;
        }
        for (const QJsonValueConstRef nodeValue : record.value(QStringLiteral("nodes")).toArray())
        {
            if (nodeValue.toObject().value(QStringLiteral("id")).toString() == node)
            {
                return nodeValue.toObject().value(QStringLiteral("configuration")).toString();
            }
        }
    }
    return {};
}

void OpenRenamePackage(RendererWorkspace& inoutWorkspace, const QTemporaryDir& project)
{
    const QString package = MakeRenamePackage(project);
    inoutWorkspace.SetProject(project.path(), 1);
    REQUIRE(inoutWorkspace.OpenGraph(QDir(package).filePath(ROOT)) == true);
    inoutWorkspace.SetLivePreview(false);
    inoutWorkspace.resize(1200, 800);
    inoutWorkspace.show();
    QCoreApplication::processEvents();
}

/// Accept the Rename Configuration dialog with name once it opens, recording its proposed name.
void AnswerRenameDialog(RendererWorkspace& inoutWorkspace, const QString& name, QString& outProposed)
{
    QTimer::singleShot(0, &inoutWorkspace, [&inoutWorkspace, name, &outProposed]() {
        QInputDialog* dialogOrNull = inoutWorkspace.findChild<QInputDialog*>();
        REQUIRE(dialogOrNull != nullptr);
        outProposed = dialogOrNull->textValue();
        dialogOrNull->setTextValue(name);
        dialogOrNull->accept();
    });
}

/// Open the canvas background menu and rename the displayed configuration through its dialog.
void RenameFromCanvas(RendererWorkspace& inoutWorkspace, const QString& name, QString& outProposed)
{
    QTimer::singleShot(0, &inoutWorkspace, [&inoutWorkspace, name, &outProposed]() {
        QMenu* menuOrNull = inoutWorkspace.findChild<QMenu*>(QStringLiteral("renderGraphBackgroundMenu"));
        REQUIRE(menuOrNull != nullptr);
        QAction* renameOrNull = menuOrNull->findChild<QAction*>(QStringLiteral("renderGraphRenameConfiguration"));
        REQUIRE(renameOrNull != nullptr);
        REQUIRE(renameOrNull->isEnabled() == true);
        AnswerRenameDialog(inoutWorkspace, name, outProposed);
        menuOrNull->close();
        renameOrNull->trigger();
    });
    RenderGraphCanvas& canvas = inoutWorkspace.GetCanvas();
    const QPoint point = canvas.viewport()->rect().bottomRight() - QPoint(20, 20);
    QContextMenuEvent context(QContextMenuEvent::Mouse, point, canvas.viewport()->mapToGlobal(point));
    QCoreApplication::sendEvent(canvas.viewport(), &context);
}
} // namespace

TEST_CASE("Configuration rename updates Subgraph callers in one history step that Save publishes",
          "[editor][render-graph][rename-configuration]")
{
    QTemporaryDir project;
    const QString package = MakeRenamePackage(project);
    RenderGraphDocument document;
    REQUIRE(document.Load(package, ROOT) == RenderGraphDocumentStatus::Ok);
    const QByteArray root = document.GetDraft(ROOT);
    const QByteArray library = document.GetDraft(LIBRARY);
    const QString shading = QStringLiteral("Shading");
    QString error = QStringLiteral("stale");
    REQUIRE(document.RenameConfiguration(LIBRARY, OTHER, shading, error) == RenderGraphDocumentStatus::Ok);
    CHECK(error.isEmpty() == true);
    CHECK(document.GetRevision() == 1);
    CHECK(document.GetHistoryNodeSelection().File == LIBRARY);
    CHECK(document.GetHistoryNodeSelection().Configuration == shading);
    const QJsonObject renamed = ReadGraph(document, LIBRARY);
    CHECK(ListRenderGraphConfigurations(renamed) == QStringList{DEFAULT, shading});
    CHECK(renamed.value(QStringLiteral("default")).toString() == DEFAULT);
    // Callers of the renamed configuration follow it, in another file and in its own file.
    CHECK(ReadCall(document, ROOT, DEFAULT, QStringLiteral("shading")) == shading);
    CHECK(ReadCall(document, LIBRARY, DEFAULT, QStringLiteral("inner")) == shading);
    // A call into another configuration of the same file keeps its target.
    CHECK(ReadCall(document, ROOT, GEOMETRIC, QStringLiteral("base")) == DEFAULT);
    // The root's render modes name root configurations, so a library rename leaves them alone.
    CHECK(ReadRenderGraphLightTransport(ReadGraph(document, ROOT)) ==
          RenderGraphLightTransport{ .Rgb = GEOMETRIC, .Wave = DIFFRACTED });

    const QByteArray renamedRoot = document.GetDraft(ROOT);
    const QByteArray renamedLibrary = document.GetDraft(LIBRARY);
    REQUIRE(document.Undo() == true);
    CHECK(document.GetDraft(ROOT) == root);
    CHECK(document.GetDraft(LIBRARY) == library);
    CHECK(document.GetHistoryNodeSelection().Configuration == OTHER);
    REQUIRE(document.Redo() == true);
    CHECK(document.GetDraft(ROOT) == renamedRoot);
    CHECK(document.GetDraft(LIBRARY) == renamedLibrary);
    CHECK(document.GetHistoryNodeSelection().Configuration == shading);

    QStringList saved;
    REQUIRE(document.Save(saved) == RenderGraphDocumentStatus::Ok);
    CHECK(saved.contains(ROOT) == true);
    CHECK(saved.contains(LIBRARY) == true);
    RenderGraphDocument reopened;
    REQUIRE(reopened.Load(package, ROOT) == RenderGraphDocumentStatus::Ok);
    CHECK(reopened.GetDraft(ROOT) == renamedRoot);
    CHECK(reopened.GetDraft(LIBRARY) == renamedLibrary);
}

TEST_CASE("Configuration rename carries the default and the render modes",
          "[editor][render-graph][rename-configuration][light-transport]")
{
    QTemporaryDir project;
    RenderGraphDocument document;
    REQUIRE(document.Load(MakeRenamePackage(project), ROOT) == RenderGraphDocumentStatus::Ok);
    QString error;
    SECTION("default")
    {
        const QString primary = QStringLiteral("Primary");
        REQUIRE(document.RenameConfiguration(ROOT, DEFAULT, primary, error) == RenderGraphDocumentStatus::Ok);
        const QJsonObject graph = ReadGraph(document, ROOT);
        CHECK(graph.value(QStringLiteral("default")).toString() == primary);
        CHECK(ListRenderGraphConfigurations(graph) == QStringList{primary, GEOMETRIC, DIFFRACTED});
        CHECK(ReadCall(document, ROOT, primary, QStringLiteral("shading")) == OTHER);
        REQUIRE(document.RenameConfiguration(LIBRARY, DEFAULT, primary, error) == RenderGraphDocumentStatus::Ok);
        CHECK(ReadGraph(document, LIBRARY).value(QStringLiteral("default")).toString() == primary);
        CHECK(ReadCall(document, ROOT, GEOMETRIC, QStringLiteral("base")) == primary);
        REQUIRE(document.Undo() == true);
        REQUIRE(document.Undo() == true);
        CHECK(ReadGraph(document, ROOT).value(QStringLiteral("default")).toString() == DEFAULT);
    }
    SECTION("wave render mode")
    {
        const QString wave = QStringLiteral("Wave");
        REQUIRE(document.RenameConfiguration(ROOT, DIFFRACTED, wave, error) == RenderGraphDocumentStatus::Ok);
        const QJsonObject graph = ReadGraph(document, ROOT);
        CHECK(ReadRenderGraphLightTransport(graph) == RenderGraphLightTransport{ .Rgb = GEOMETRIC, .Wave = wave });
        CHECK(IsRenderGraphLightTransportUsable(ReadRenderGraphLightTransport(graph),
                                                ListRenderGraphConfigurations(graph)) == true);
        CHECK(graph.value(QStringLiteral("default")).toString() == DEFAULT);
        REQUIRE(document.Undo() == true);
        CHECK(ReadRenderGraphLightTransport(ReadGraph(document, ROOT)) ==
              RenderGraphLightTransport{ .Rgb = GEOMETRIC, .Wave = DIFFRACTED });
    }
    SECTION("RGB render mode")
    {
        const QString rgb = QStringLiteral("Rgb");
        REQUIRE(document.RenameConfiguration(ROOT, GEOMETRIC, rgb, error) == RenderGraphDocumentStatus::Ok);
        CHECK(ReadRenderGraphLightTransport(ReadGraph(document, ROOT)) ==
              RenderGraphLightTransport{ .Rgb = rgb, .Wave = DIFFRACTED });
        CHECK(ReadCall(document, ROOT, rgb, QStringLiteral("base")) == DEFAULT);
    }
    CHECK(error.isEmpty() == true);
}

TEST_CASE("Configuration rename rejects invalid requests without changing the draft",
          "[editor][render-graph][rename-configuration]")
{
    QTemporaryDir project;
    RenderGraphDocument document;
    REQUIRE(document.Load(MakeRenamePackage(project), ROOT) == RenderGraphDocumentStatus::Ok);
    QString file = ROOT;
    QString configuration = DIFFRACTED;
    QString name = QStringLiteral("Wave");
    QString repair;
    RenderGraphDocumentStatus expected = RenderGraphDocumentStatus::InvalidEdit;
    SECTION("existing name")
    {
        name = GEOMETRIC;
        repair = QStringLiteral("already has a configuration named Geometric");
    }
    SECTION("invalid name")
    {
        name = QStringLiteral("bad name");
        repair = QStringLiteral("beginning with a letter");
    }
    SECTION("empty name")
    {
        name.clear();
        repair = QStringLiteral("beginning with a letter");
    }
    SECTION("missing configuration")
    {
        configuration = QStringLiteral("Missing");
        expected = RenderGraphDocumentStatus::NotFound;
        repair = QStringLiteral("Select an existing configuration");
    }
    SECTION("missing file")
    {
        file = QStringLiteral("missing.lurender.json");
        expected = RenderGraphDocumentStatus::NotFound;
        repair = QStringLiteral("Select an existing configuration");
    }
    const QByteArray root = document.GetDraft(ROOT);
    const QByteArray library = document.GetDraft(LIBRARY);
    const uint64 revision = document.GetRevision();
    const bool canUndo = document.CanUndo();
    QString error;
    CHECK(document.RenameConfiguration(file, configuration, name, error) == expected);
    CHECK(error.contains(repair) == true);
    CHECK(document.GetDraft(ROOT) == root);
    CHECK(document.GetDraft(LIBRARY) == library);
    CHECK(document.GetRevision() == revision);
    CHECK(document.CanUndo() == canUndo);
}

TEST_CASE("Configuration rename to the same name adds no history", "[editor][render-graph][rename-configuration]")
{
    QTemporaryDir project;
    RenderGraphDocument document;
    REQUIRE(document.Load(MakeRenamePackage(project), ROOT) == RenderGraphDocumentStatus::Ok);
    QString error = QStringLiteral("stale");
    CHECK(document.RenameConfiguration(ROOT, GEOMETRIC, GEOMETRIC, error) == RenderGraphDocumentStatus::Ok);
    CHECK(error.isEmpty() == true);
    CHECK(document.GetRevision() == 0);
    CHECK(document.CanUndo() == false);
}

TEST_CASE("Canvas menu renames the World viewport configuration with Properties hidden",
          "[editor][render-graph][rename-configuration][selection]")
{
    QTemporaryDir project;
    RendererWorkspace workspace({});
    OpenRenamePackage(workspace, project);
    QWidget* properties = workspace.findChild<QWidget*>(QStringLiteral("renderGraphProperties"));
    REQUIRE(properties != nullptr);
    properties->hide();
    REQUIRE(workspace.SelectNode(ROOT, DIFFRACTED, {}) == true);
    workspace.SetConfiguration(DIFFRACTED);
    REQUIRE(workspace.GetConfiguration() == DIFFRACTED);
    RenderGraphDocument& document = workspace.GetDocument();
    const QByteArray root = document.GetDraft(ROOT);
    const QString wave = QStringLiteral("Wave");

    QString proposed;
    RenameFromCanvas(workspace, wave, proposed);
    CHECK(proposed == DIFFRACTED);
    CHECK(properties->isVisible() == false);
    CHECK(document.GetRevision() == 1);
    CHECK(workspace.GetCanvas().GetFile() == ROOT);
    CHECK(workspace.GetCanvas().GetConfiguration() == wave);
    CHECK(ReadRenderGraphLightTransport(ReadGraph(document, ROOT)) ==
          RenderGraphLightTransport{ .Rgb = GEOMETRIC, .Wave = wave });
    // The World viewport keeps building the renamed configuration rather than the default.
    CHECK(workspace.GetConfiguration() == wave);
    CHECK(workspace.GetConfigurations().contains(wave) == true);
    CHECK(workspace.GetStatusText().contains(QStringLiteral("Renamed")) == true);

    workspace.Undo();
    CHECK(document.GetDraft(ROOT) == root);
    CHECK(workspace.GetCanvas().GetConfiguration() == DIFFRACTED);
    CHECK(workspace.GetConfiguration() == DIFFRACTED);
    workspace.Redo();
    CHECK(workspace.GetCanvas().GetConfiguration() == wave);
    CHECK(workspace.GetConfiguration() == wave);

    // A rejected name is reported where the user acted and leaves the draft alone.
    const QByteArray renamed = document.GetDraft(ROOT);
    const uint64 revision = document.GetRevision();
    RenameFromCanvas(workspace, GEOMETRIC, proposed);
    CHECK(proposed == wave);
    CHECK(document.GetDraft(ROOT) == renamed);
    CHECK(document.GetRevision() == revision);
    CHECK(workspace.GetStatusText().contains(QStringLiteral("already has a configuration named Geometric")) == true);
    CHECK(workspace.GetConfiguration() == wave);

    REQUIRE(workspace.Save() == true);
    RenderGraphDocument reopened;
    REQUIRE(reopened.Load(document.GetPackageRoot(), ROOT) == RenderGraphDocumentStatus::Ok);
    CHECK(ReadRenderGraphLightTransport(ReadGraph(reopened, ROOT)) ==
          RenderGraphLightTransport{ .Rgb = GEOMETRIC, .Wave = wave });
}

TEST_CASE("Graph tree configuration rows offer Rename Configuration",
          "[editor][render-graph][rename-configuration][selection]")
{
    QTemporaryDir project;
    RendererWorkspace workspace({});
    OpenRenamePackage(workspace, project);
    QTreeWidget* tree = workspace.findChild<QTreeWidget*>(QStringLiteral("renderGraphTree"));
    REQUIRE(tree != nullptr);
    tree->expandAll();
    QTreeWidgetItem* configurationOrNull = nullptr;
    for (int32 i = 0; i < tree->topLevelItemCount(); ++i)
    {
        QTreeWidgetItem* file = tree->topLevelItem(i);
        for (int32 j = 0; j < file->childCount(); ++j)
        {
            if (file->child(j)->data(0, Qt::UserRole).toString() == LIBRARY &&
                file->child(j)->data(0, Qt::UserRole + 1).toString() == OTHER)
            {
                configurationOrNull = file->child(j);
            }
        }
    }
    REQUIRE(configurationOrNull != nullptr);
    const QString shading = QStringLiteral("Shading");
    QString proposed;
    QString label;
    QTimer::singleShot(0, &workspace, [&workspace, &shading, &proposed, &label]() {
        QMenu* menuOrNull = workspace.findChild<QMenu*>(QStringLiteral("renderGraphBackgroundMenu"));
        REQUIRE(menuOrNull != nullptr);
        QAction* renameOrNull =
            menuOrNull->findChild<QAction*>(QStringLiteral("renderGraphRenameSelectedConfiguration"));
        REQUIRE(renameOrNull != nullptr);
        REQUIRE(renameOrNull->isEnabled() == true);
        label = renameOrNull->text();
        AnswerRenameDialog(workspace, shading, proposed);
        menuOrNull->close();
        renameOrNull->trigger();
    });
    Q_EMIT tree->customContextMenuRequested(tree->visualItemRect(configurationOrNull).center());
    CHECK(label == QStringLiteral("Rename Configuration..."));
    CHECK(proposed == OTHER);
    CHECK(workspace.GetCanvas().GetFile() == LIBRARY);
    CHECK(workspace.GetCanvas().GetConfiguration() == shading);
    CHECK(ReadCall(workspace.GetDocument(), ROOT, DEFAULT, QStringLiteral("shading")) == shading);
    // A library rename leaves the World viewport on the root default.
    CHECK(workspace.GetConfiguration() == DEFAULT);
    workspace.Undo();
    CHECK(workspace.GetCanvas().GetConfiguration() == OTHER);
    CHECK(ReadCall(workspace.GetDocument(), ROOT, DEFAULT, QStringLiteral("shading")) == OTHER);
}
