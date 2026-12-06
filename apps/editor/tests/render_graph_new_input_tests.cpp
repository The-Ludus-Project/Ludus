#include "internal/render_graph_canvas.h"
#include "internal/render_graph_new_input.h"
#include "internal/render_graph_pipeline_node.h"
#include "internal/renderer_workspace.h"

#include <catch2/catch_test_macros.hpp>

#include <QAction>
#include <QApplication>
#include <QContextMenuEvent>
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QGraphicsItem>
#include <QGraphicsScene>
#include <QGraphicsTextItem>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QMenu>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>

using namespace ludus::editor;
using namespace ludus::foundation;
namespace
{
const QString ROOT_GRAPH = QStringLiteral("main.lurender.json");
const QString CHILD_GRAPH = QStringLiteral("child.lurender.json");
const QString DEFAULT_CONFIGURATION = QStringLiteral("Default");
constexpr int32 WINDOW_WIDTH = 1400;
constexpr int32 WINDOW_HEIGHT = 900;

QJsonObject MakeComputeNode(const QString& identity, const QString& program)
{
    QJsonObject node = MakePipelineNode(QStringLiteral("ComputePipeline"), identity);
    node.insert(QStringLiteral("shaders"),
                QJsonArray{QJsonObject{{QStringLiteral("id"), QStringLiteral("compute")},
                                       {QStringLiteral("stage"), QStringLiteral("compute")},
                                       {QStringLiteral("program"), program}}});
    return node;
}

/// A version 2 package with a free compute pass, two passes sharing one program, a Subgraph whose configuration
/// only it uses, two Subgraphs sharing a configuration, an Export with fixed inputs and one configuration output.
QString MakeNewInputPackage(const QTemporaryDir& project)
{
    QJsonObject graph = QJsonDocument::fromJson(QByteArrayLiteral(R"JSON({
      "version":2,"id":"Main","default":"Default","configurations":[{
        "id":"Default","inputs":[],
        "outputs":[{"id":"existing","type":"ColorTexture","source":"","required":false}],
        "nodes":[
          {"id":"color","kind":"Target","type":"ColorTexture","format":"RGBA8Unorm","samples":1,"extent":[96,64],"initialized":false,"imported":false,"presentation":false},
          {"id":"depth","kind":"Target","type":"DepthTexture","format":"Depth32Float","samples":1,"extent":[96,64],"initialized":false,"imported":false,"presentation":false},
          {"id":"child","kind":"Subgraph","asset":"child.lurender.json","configuration":"Default"},
          {"id":"twin","kind":"Subgraph","asset":"child.lurender.json","configuration":"Shared"},
          {"id":"twin2","kind":"Subgraph","asset":"child.lurender.json","configuration":"Shared"},
          {"id":"output","kind":"Export","type":"ColorTexture"}],
        "edges":[]}]})JSON"))
                            .object();
    QJsonArray records = graph.value(QStringLiteral("configurations")).toArray();
    QJsonObject record = records.at(0).toObject();
    QJsonArray nodes = record.value(QStringLiteral("nodes")).toArray();
    nodes.append(MakeComputeNode(QStringLiteral("shade"), QStringLiteral("Shade")));
    nodes.append(MakeComputeNode(QStringLiteral("shared"), QStringLiteral("Common")));
    nodes.append(MakeComputeNode(QStringLiteral("shared2"), QStringLiteral("Common")));
    record.insert(QStringLiteral("nodes"), nodes);
    records.replace(0, record);
    graph.insert(QStringLiteral("configurations"), records);
    const QByteArray child = QByteArrayLiteral(R"JSON({"version":2,"id":"Child","default":"Default","configurations":[
      {"id":"Default","inputs":[],"outputs":[],"nodes":[],"edges":[]},
      {"id":"Shared","inputs":[],"outputs":[],"nodes":[],"edges":[]}]})JSON");
    const QString package = QDir(project.path()).filePath(QStringLiteral("graphs"));
    REQUIRE(QDir().mkpath(package) == true);
    for (const QString& file : {ROOT_GRAPH, CHILD_GRAPH})
    {
        QFile output(QDir(package).filePath(file));
        REQUIRE(output.open(QIODevice::WriteOnly) == true);
        const QByteArray bytes = file == ROOT_GRAPH ? EncodeCanonicalJson(graph) : child;
        REQUIRE(output.write(bytes) == bytes.size());
    }
    return package;
}

QJsonObject FindRecord(const QJsonArray& records, const QString& identity)
{
    for (const QJsonValueConstRef value : records)
    {
        if (value.toObject().value(QStringLiteral("id")).toString() == identity)
        {
            return value.toObject();
        }
    }
    return {};
}

QJsonObject ReadConfiguration(const RenderGraphDocument& document,
                              const QString& file = ROOT_GRAPH,
                              const QString& configuration = DEFAULT_CONFIGURATION)
{
    QJsonObject graph;
    REQUIRE(document.GetGraph(file, graph) == true);
    return FindRecord(graph.value(QStringLiteral("configurations")).toArray(), configuration);
}

QJsonArray ReadInputs(const RenderGraphDocument& document, const QString& node)
{
    return FindRecord(ReadConfiguration(document).value(QStringLiteral("nodes")).toArray(), node)
        .value(QStringLiteral("inputs"))
        .toArray();
}

bool HasEdge(const RenderGraphDocument& document, const QString& from, const QString& to)
{
    for (const QJsonValueConstRef edge : ReadConfiguration(document).value(QStringLiteral("edges")).toArray())
    {
        if (edge.toObject().value(QStringLiteral("from")).toString() == from &&
            edge.toObject().value(QStringLiteral("to")).toString() == to)
        {
            return true;
        }
    }
    return false;
}

/// The dashed row a body drop would add, or null when none is shown.
QGraphicsItem* FindNewInputRow(const RenderGraphCanvas& canvas, const QString& endpoint)
{
    for (QGraphicsItem* item : canvas.scene()->items())
    {
        if (item->data(0).toString() == QStringLiteral("#new-input:") + endpoint)
        {
            return item;
        }
    }
    return nullptr;
}

QString ReadLinkHint(const RenderGraphCanvas& canvas)
{
    for (QGraphicsItem* item : canvas.scene()->items())
    {
        if (item->type() == QGraphicsTextItem::Type && item->isVisible() == true)
        {
            return static_cast<QGraphicsTextItem*>(item)->toPlainText();
        }
    }
    return {};
}

/// A viewport point on node's card, in the middle between its input and output columns.
QPoint GetBodyPoint(const RenderGraphCanvas& canvas, const QString& node)
{
    for (QGraphicsItem* item : canvas.scene()->items())
    {
        if (item->data(0).toString() == node)
        {
            return canvas.mapFromScene(item->sceneBoundingRect().center());
        }
    }
    FAIL("no card for " + node.toStdString());
    return {};
}
} // namespace

TEST_CASE("a new input is planned from the dragged output and added with its connection in one undo step",
          "[editor][render-graph][canvas-editing][new-input]")
{
    QTemporaryDir project;
    RenderGraphDocument document;
    REQUIRE(document.Load(MakeNewInputPackage(project), ROOT_GRAPH) == RenderGraphDocumentStatus::Ok);
    const QByteArray original = document.GetDraft(ROOT_GRAPH);
    const QByteArray originalChild = document.GetDraft(CHILD_GRAPH);
    const auto plan = [&document](const QString& from, const QString& node) {
        return PlanRenderGraphNewInput(document, ROOT_GRAPH, DEFAULT_CONFIGURATION, from, node);
    };
    const auto apply = [&document](const QString& from, const QString& node, const RenderGraphNewInputPlan& planned) {
        QString error;
        const RenderGraphDocumentStatus status =
            document
                .ConnectToNewInput(ROOT_GRAPH, DEFAULT_CONFIGURATION, from, node, planned.Port, planned.Type, error);
        INFO(error.toStdString());
        return status;
    };

    SECTION("pipeline node gains a required Read Input named after the source port")
    {
        const RenderGraphNewInputPlan first = plan(QStringLiteral("color.texture"), QStringLiteral("shade"));
        REQUIRE(first.IsLegal() == true);
        CHECK(first.Port == QStringLiteral("texture"));
        CHECK(first.Type == QStringLiteral("ColorTexture"));
        CHECK(first.To == QStringLiteral("shade.texture"));
        const uint64 revision = document.GetRevision();
        REQUIRE(apply(QStringLiteral("color.texture"), QStringLiteral("shade"), first) ==
                RenderGraphDocumentStatus::Ok);
        CHECK(document.GetRevision() == revision + 1);
        const QJsonArray inputs = ReadInputs(document, QStringLiteral("shade"));
        REQUIRE(inputs.size() == 1);
        CHECK(inputs.at(0).toObject() == QJsonObject{{QStringLiteral("id"), QStringLiteral("texture")},
                                                     {QStringLiteral("type"), QStringLiteral("ColorTexture")},
                                                     {QStringLiteral("required"), true}});
        CHECK(HasEdge(document, QStringLiteral("color.texture"), QStringLiteral("shade.texture")) == true);
        // A second wire from a port with the same name gets a numbered port.
        const RenderGraphNewInputPlan second = plan(QStringLiteral("depth.texture"), QStringLiteral("shade"));
        REQUIRE(second.IsLegal() == true);
        CHECK(second.Port == QStringLiteral("texture2"));
        CHECK(second.Type == QStringLiteral("DepthTexture"));
        REQUIRE(document.Undo() == true);
        CHECK(document.GetDraft(ROOT_GRAPH) == original);
    }
    SECTION("Subgraph's configuration gains the input and the caller connects it in the same step")
    {
        const RenderGraphNewInputPlan planned = plan(QStringLiteral("color.texture"), QStringLiteral("child"));
        REQUIRE(planned.IsLegal() == true);
        CHECK(planned.To == QStringLiteral("child.texture"));
        REQUIRE(apply(QStringLiteral("color.texture"), QStringLiteral("child"), planned) ==
                RenderGraphDocumentStatus::Ok);
        const QJsonArray inputs =
            ReadConfiguration(document, CHILD_GRAPH, DEFAULT_CONFIGURATION).value(QStringLiteral("inputs")).toArray();
        REQUIRE(inputs.size() == 1);
        CHECK(inputs.at(0).toObject().value(QStringLiteral("id")).toString() == QStringLiteral("texture"));
        CHECK(inputs.at(0).toObject().value(QStringLiteral("type")).toString() == QStringLiteral("ColorTexture"));
        CHECK(HasEdge(document, QStringLiteral("color.texture"), QStringLiteral("child.texture")) == true);
        REQUIRE(document.Undo() == true);
        CHECK(document.GetDraft(ROOT_GRAPH) == original);
        CHECK(document.GetDraft(CHILD_GRAPH) == originalChild);
    }
    SECTION("configuration outputs gain an optional output sourced from the wire")
    {
        const RenderGraphNewInputPlan planned = plan(QStringLiteral("color.texture"), QStringLiteral("#outputs"));
        REQUIRE(planned.IsLegal() == true);
        CHECK(planned.To == QStringLiteral("#outputs.texture"));
        REQUIRE(apply(QStringLiteral("color.texture"), QStringLiteral("#outputs"), planned) ==
                RenderGraphDocumentStatus::Ok);
        const QJsonObject added = FindRecord(ReadConfiguration(document).value(QStringLiteral("outputs")).toArray(),
                                             QStringLiteral("texture"));
        CHECK(added == QJsonObject{{QStringLiteral("id"), QStringLiteral("texture")},
                                   {QStringLiteral("type"), QStringLiteral("ColorTexture")},
                                   {QStringLiteral("source"), QStringLiteral("color.texture")},
                                   {QStringLiteral("required"), false}});
        REQUIRE(document.Undo() == true);
        CHECK(document.GetDraft(ROOT_GRAPH) == original);
    }
    SECTION("targets that cannot take a new input explain why and leave the draft unchanged")
    {
        const RenderGraphNewInputPlan shared = plan(QStringLiteral("color.texture"), QStringLiteral("shared"));
        CHECK(shared.Code == QStringLiteral("SharedProgram"));
        CHECK(shared.Reason.contains(QStringLiteral("shared2")) == true);
        const RenderGraphNewInputPlan twin = plan(QStringLiteral("color.texture"), QStringLiteral("twin"));
        CHECK(twin.Code == QStringLiteral("SharedConfiguration"));
        CHECK(twin.Reason.contains(QStringLiteral("twin2")) == true);
        const RenderGraphNewInputPlan fixed = plan(QStringLiteral("depth.texture"), QStringLiteral("output"));
        CHECK(fixed.Code == QStringLiteral("Port"));
        CHECK(fixed.Reason.contains(QStringLiteral("fixed inputs")) == true);
        const RenderGraphNewInputPlan source = plan(QStringLiteral("color.texture"), QStringLiteral("input"));
        CHECK(source.IsLegal() == false);
        const RenderGraphNewInputPlan unknown = plan(QStringLiteral("color.missing"), QStringLiteral("shade"));
        CHECK(unknown.Code == QStringLiteral("Port"));
        QString error;
        CHECK(document.ConnectToNewInput(ROOT_GRAPH,
                                         DEFAULT_CONFIGURATION,
                                         QStringLiteral("depth.texture"),
                                         QStringLiteral("output"),
                                         QStringLiteral("depth"),
                                         QStringLiteral("DepthTexture"),
                                         error) == RenderGraphDocumentStatus::InvalidEdit);
        CHECK(error.isEmpty() == false);
        CHECK(document.GetDraft(ROOT_GRAPH) == original);
        CHECK(document.CanUndo() == false);
    }
    SECTION("a full pipeline port list is rejected with its limit")
    {
        QJsonObject graph;
        REQUIRE(document.GetGraph(ROOT_GRAPH, graph) == true);
        QJsonArray records = graph.value(QStringLiteral("configurations")).toArray();
        QJsonObject record = records.at(0).toObject();
        QJsonArray nodes = record.value(QStringLiteral("nodes")).toArray();
        for (qsizetype index = 0; index < nodes.size(); ++index)
        {
            QJsonObject node = nodes.at(index).toObject();
            if (node.value(QStringLiteral("id")).toString() == QStringLiteral("shade"))
            {
                QJsonArray inputs;
                for (int32 port = 0; port < MAX_PIPELINE_PORTS; ++port)
                {
                    inputs.append(QJsonObject{{QStringLiteral("id"), QStringLiteral("value%1").arg(port)},
                                              {QStringLiteral("type"), QStringLiteral("Float32")},
                                              {QStringLiteral("required"), false}});
                }
                node.insert(QStringLiteral("inputs"), inputs);
                nodes.replace(index, node);
            }
        }
        record.insert(QStringLiteral("nodes"), nodes);
        records.replace(0, record);
        graph.insert(QStringLiteral("configurations"), records);
        REQUIRE(document.SetText(ROOT_GRAPH, EncodeCanonicalJson(graph)) == RenderGraphDocumentStatus::Ok);
        const RenderGraphNewInputPlan full = plan(QStringLiteral("color.texture"), QStringLiteral("shade"));
        CHECK(full.Code == QStringLiteral("Capacity"));
        CHECK(full.Reason.contains(QString::number(MAX_PIPELINE_PORTS)) == true);
    }
}

TEST_CASE("dropping a wire on a card adds a matching input, or connects a free one, with Properties hidden",
          "[editor][render-graph][canvas-editing][new-input]")
{
    QTemporaryDir project;
    RendererWorkspace workspace({});
    workspace.SetProject(project.path(), 1);
    REQUIRE(workspace.OpenGraph(QDir(MakeNewInputPackage(project)).filePath(ROOT_GRAPH)) == true);
    workspace.SetLivePreview(false);
    workspace.resize(WINDOW_WIDTH, WINDOW_HEIGHT);
    workspace.show();
    QWidget* properties = workspace.findChild<QWidget*>(QStringLiteral("renderGraphProperties"));
    REQUIRE(properties != nullptr);
    properties->hide();
    QCoreApplication::processEvents();
    RenderGraphCanvas& canvas = workspace.GetCanvas();
    RenderGraphDocument& document = workspace.GetDocument();
    canvas.fitInView(canvas.sceneRect(), Qt::KeepAspectRatio);
    const QByteArray original = document.GetDraft(ROOT_GRAPH);
    const QPoint source = canvas.mapFromScene(canvas.GetPortPosition(QStringLiteral("color.texture"), true));

    SECTION("a card with no input for the wire shows the new input before release")
    {
        const QPoint body = GetBodyPoint(canvas, QStringLiteral("shade"));
        QTest::mousePress(canvas.viewport(), Qt::LeftButton, Qt::NoModifier, source);
        QTest::mouseMove(canvas.viewport(), body);
        CHECK(FindNewInputRow(canvas, QStringLiteral("shade.texture")) != nullptr);
        CHECK(ReadLinkHint(canvas).contains(QStringLiteral("Add input texture (ColorTexture) to shade")) == true);
        CHECK(document.GetDraft(ROOT_GRAPH) == original);
        // Leaving the card removes the row without editing.
        QTest::mouseMove(canvas.viewport(), source + QPoint(4, 0));
        CHECK(FindNewInputRow(canvas, QStringLiteral("shade.texture")) == nullptr);
        QTest::mouseMove(canvas.viewport(), body);
        QTest::mouseRelease(canvas.viewport(), Qt::LeftButton, Qt::NoModifier, body);
        CHECK(FindNewInputRow(canvas, QStringLiteral("shade.texture")) == nullptr);
        REQUIRE(ReadInputs(document, QStringLiteral("shade")).size() == 1);
        CHECK(HasEdge(document, QStringLiteral("color.texture"), QStringLiteral("shade.texture")) == true);
        CHECK(canvas.GetPortType(QStringLiteral("shade.texture"), false) == QStringLiteral("ColorTexture"));
        QLabel* status = workspace.findChild<QLabel*>(QStringLiteral("renderGraphStatus"));
        REQUIRE(status != nullptr);
        CHECK(status->text().contains(QStringLiteral("Undo removes")) == true);
        workspace.Undo();
        CHECK(document.GetDraft(ROOT_GRAPH) == original);
    }
    SECTION("a card with a free input that accepts the wire connects that input")
    {
        const QPoint body = GetBodyPoint(canvas, QStringLiteral("output"));
        QTest::mousePress(canvas.viewport(), Qt::LeftButton, Qt::NoModifier, source);
        QTest::mouseMove(canvas.viewport(), body);
        CHECK(ReadLinkHint(canvas).contains(QStringLiteral("Connect to output.texture")) == true);
        QTest::mouseRelease(canvas.viewport(), Qt::LeftButton, Qt::NoModifier, body);
        CHECK(HasEdge(document, QStringLiteral("color.texture"), QStringLiteral("output.texture")) == true);
        CHECK(ReadInputs(document, QStringLiteral("output")).isEmpty() == true);
        workspace.Undo();
        CHECK(document.GetDraft(ROOT_GRAPH) == original);
    }
    SECTION("a card that cannot take the wire says why and keeps the draft")
    {
        QSignalSpy rejected(&canvas, &RenderGraphCanvas::LinkRejected);
        const QPoint body = GetBodyPoint(canvas, QStringLiteral("shared"));
        QTest::mousePress(canvas.viewport(), Qt::LeftButton, Qt::NoModifier, source);
        QTest::mouseMove(canvas.viewport(), body);
        CHECK(ReadLinkHint(canvas).startsWith(QStringLiteral("SharedProgram:")) == true);
        CHECK(FindNewInputRow(canvas, QStringLiteral("shared.texture")) == nullptr);
        QTest::mouseRelease(canvas.viewport(), Qt::LeftButton, Qt::NoModifier, body);
        CHECK(rejected.count() == 1);
        CHECK(document.GetDraft(ROOT_GRAPH) == original);
        CHECK(document.CanUndo() == false);
    }
    SECTION("the output's menu offers the same new inputs without a drag")
    {
        QStringList offered;
        QTimer::singleShot(0, &canvas, [&offered]() {
            QMenu* menuOrNull = qobject_cast<QMenu*>(QApplication::activePopupWidget());
            REQUIRE(menuOrNull != nullptr);
            QMenu* newInputs = menuOrNull->findChild<QMenu*>(QStringLiteral("renderGraphConnectNewInputMenu"));
            REQUIRE(newInputs != nullptr);
            QAction* choiceOrNull = nullptr;
            for (QAction* action : newInputs->actions())
            {
                offered.append(action->data().toString());
                if (action->data().toString() == QStringLiteral("child.texture"))
                {
                    choiceOrNull = action;
                }
            }
            REQUIRE(choiceOrNull != nullptr);
            menuOrNull->close();
            choiceOrNull->trigger();
        });
        QContextMenuEvent context(QContextMenuEvent::Mouse, source, canvas.viewport()->mapToGlobal(source));
        QApplication::sendEvent(canvas.viewport(), &context);
        CHECK(offered.contains(QStringLiteral("shade.texture")) == true);
        CHECK(offered.contains(QStringLiteral("#outputs.texture")) == true);
        CHECK(offered.contains(QStringLiteral("shared.texture")) == false);
        CHECK(offered.contains(QStringLiteral("twin.texture")) == false);
        CHECK(offered.contains(QStringLiteral("output.texture")) == false);
        CHECK(HasEdge(document, QStringLiteral("color.texture"), QStringLiteral("child.texture")) == true);
        workspace.Undo();
        CHECK(document.GetDraft(ROOT_GRAPH) == original);
    }
}
