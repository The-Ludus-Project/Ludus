#include "internal/render_graph_minimap.h"
#include "internal/render_graph_reroutes.h"
#include "internal/renderer_workspace.h"

#include <catch2/catch_test_macros.hpp>

#include <QAction>
#include <QApplication>
#include <QContextMenuEvent>
#include <QDir>
#include <QFile>
#include <QGraphicsPathItem>
#include <QGraphicsScene>
#include <QGraphicsTextItem>
#include <QJsonArray>
#include <QJsonObject>
#include <QLabel>
#include <QMenu>
#include <QPixmap>
#include <QScreen>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>
#include <QWheelEvent>

/// @file
/// One wire replacement at a time through the native canvas, with Properties hidden: what the pending
/// preview names, what a release commits and what one Undo restores.

using namespace ludus::editor;
using namespace ludus::foundation;

namespace
{
const QString ROOT_GRAPH = QStringLiteral("main.lurender.json");
const QString LIBRARY_GRAPH = QStringLiteral("rasterize.lurender.json");
const QString FORWARD_GRAPH = QStringLiteral("forward.lurender.json");
const QString DEFAULT_CONFIGURATION = QStringLiteral("Default");
/// Two occupied, compatible inputs with different sources, one new source and one input it cannot feed.
const QString FIRST_INPUT = QStringLiteral("first.color");
const QString FIRST_SOURCE = QStringLiteral("raster.color");
const QString SECOND_INPUT = QStringLiteral("second.color");
const QString SECOND_SOURCE = QStringLiteral("relay.color");
const QString NEW_SOURCE = QStringLiteral("other.color");
const QString DEPTH_INPUT = QStringLiteral("other.depth");
constexpr int32 VALIDATION_TIMEOUT_MILLISECONDS = 30000;

QJsonObject MakeWire(const QString& from, const QString& to)
{
    return QJsonObject{{QStringLiteral("from"), from}, {QStringLiteral("to"), to}};
}

QJsonObject MakeRoute(const QString& from, const QString& to, QPoint point)
{
    QJsonObject route = MakeWire(from, to);
    route.insert(QStringLiteral("points"),
                 QJsonArray{QJsonObject{{QStringLiteral("x"), point.x()}, {QStringLiteral("y"), point.y()}}});
    return route;
}

/// The offscreen sample extended with a second raster pass (`other`) and three forwarding cards.
class WireReplacementFixture final
{
public:
    WireReplacementFixture()
        : mWorkspace({QString::fromUtf8(LUDUS_TEST_PYTHON), {}, QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT)})
    {
        writePackage();
        mWorkspace.SetProject(mProject.path(), 1);
        REQUIRE(mWorkspace.OpenGraph(QDir(getPackage()).filePath(ROOT_GRAPH)) == true);
        mWorkspace.SetLivePreview(false);
        authorGraph();
        REQUIRE(mWorkspace.Save() == true);
        GetCanvas().ShowConfiguration(ROOT_GRAPH, DEFAULT_CONFIGURATION);
        showCanvas();
    }

    [[nodiscard]] RendererWorkspace& GetWorkspace() noexcept
    {
        return mWorkspace;
    }

    [[nodiscard]] RenderGraphCanvas& GetCanvas()
    {
        return mWorkspace.GetCanvas();
    }

    [[nodiscard]] RenderGraphDocument& GetDocument()
    {
        return mWorkspace.GetDocument();
    }

    [[nodiscard]] QByteArray GetDraft()
    {
        return GetDocument().GetDraft(ROOT_GRAPH);
    }

    /// Viewport position of a port, which must be reachable without scrolling.
    [[nodiscard]] QPoint GetPort(const QString& endpoint, bool isOutput = false)
    {
        const QPoint position = GetCanvas().mapFromScene(GetCanvas().GetPortPosition(endpoint, isOutput));
        INFO(endpoint.toStdString() << " at " << position.x() << "," << position.y() << " in "
                                    << GetCanvas().viewport()->width() << "x" << GetCanvas().viewport()->height());
        REQUIRE(GetCanvas().viewport()->rect().contains(position) == true);
        return position;
    }

    /// A viewport position over neither a card nor a port.
    [[nodiscard]] QPoint GetEmptyPoint()
    {
        const QPointF between =
            (GetCanvas().GetPortPosition(FIRST_INPUT, false) + GetCanvas().GetPortPosition(SECOND_INPUT, false)) / 2;
        const QPoint position = GetCanvas().mapFromScene(between);
        REQUIRE(GetCanvas().FindNodeAt(position).isEmpty() == true);
        return position;
    }

    void Press(const QString& source)
    {
        QTest::mousePress(GetCanvas().viewport(), Qt::LeftButton, Qt::NoModifier, GetPort(source, true));
    }

    void Move(QPoint position)
    {
        QTest::mouseMove(GetCanvas().viewport(), position);
    }

    void Release(QPoint position)
    {
        QTest::mouseRelease(GetCanvas().viewport(), Qt::LeftButton, Qt::NoModifier, position);
    }

    /// Two-finger touchpad scroll with a stationary pointer: content moves by delta.
    void Pan(QPoint pointer, QPoint delta)
    {
        QWidget* viewport = GetCanvas().viewport();
        QWheelEvent scroll(pointer,
                           viewport->mapToGlobal(pointer),
                           delta,
                           delta,
                           Qt::LeftButton,
                           Qt::NoModifier,
                           Qt::ScrollUpdate,
                           false);
        QApplication::sendEvent(viewport, &scroll);
    }

    /// Current text beside the dragged wire; empty when hidden.
    [[nodiscard]] QString GetHint()
    {
        for (QGraphicsItem* item : GetCanvas().scene()->items())
        {
            if (item->isVisible() == true && item->data(0).toString() == QStringLiteral("#link-feedback"))
            {
                return static_cast<QGraphicsTextItem*>(item)->toPlainText();
            }
        }
        return {};
    }

    /// Whether the canvas draws a wire between two ports. Call it with no drag in progress.
    [[nodiscard]] bool IsWireDrawn(const QString& from, const QString& to)
    {
        for (QGraphicsItem* item : GetCanvas().scene()->items())
        {
            const QGraphicsPathItem* pathOrNull = qgraphicsitem_cast<QGraphicsPathItem*>(item);
            if (pathOrNull != nullptr && doesPathJoin(*pathOrNull, from, to) == true)
            {
                return true;
            }
        }
        return false;
    }

    /// The hint names this replacement and the one dashed stroke follows the wire it removes.
    void RequireReplacementPreview(const QString& input, const QString& current, const QString& proposed)
    {
        const QString expected =
            QStringLiteral("Replace source at %1\nCurrent: %2\nProposed: %3").arg(input, current, proposed);
        CHECK(GetHint().toStdString() == expected.toStdString());
        const QVector<QGraphicsPathItem*> markers = findMarkers();
        REQUIRE(markers.size() == 1);
        CHECK(doesPathJoin(*markers.constFirst(), current, input) == true);
    }

    /// No replacement is pending.
    void RequireNoReplacementPreview()
    {
        CHECK(GetHint().contains(QStringLiteral("Replace source")) == false);
        CHECK(findMarkers().isEmpty() == true);
    }

    /// The draft connects input to exactly this source and the canvas draws that wire.
    void RequireSource(const QString& input, const QString& source)
    {
        INFO(input.toStdString() << " from " << source.toStdString());
        QStringList sources;
        const QJsonArray wires = getConfiguration().value(QStringLiteral("edges")).toArray();
        for (const QJsonValueConstRef wire : wires)
        {
            if (wire.toObject().value(QStringLiteral("to")).toString() == input)
            {
                sources.append(wire.toObject().value(QStringLiteral("from")).toString());
            }
        }
        CHECK(sources == QStringList{source});
        CHECK(IsWireDrawn(source, input) == true);
    }

    /// Both inputs keep the sources, reroutes and draft bytes they started with.
    void RequireOriginal(const QByteArray& original)
    {
        CHECK(GetDraft() == original);
        RequireSource(FIRST_INPUT, FIRST_SOURCE);
        RequireSource(SECOND_INPUT, SECOND_SOURCE);
        CHECK(GetRoute(FIRST_SOURCE, FIRST_INPUT) == QVector<QPointF>{QPointF(FIRST_REROUTE)});
        CHECK(GetRoute(SECOND_SOURCE, SECOND_INPUT) == QVector<QPointF>{QPointF(SECOND_REROUTE)});
    }

    /// One committed replacement: a single Undo returns to before, and Redo to the committed draft.
    void RequireOneUndo(const QByteArray& before)
    {
        const QByteArray committed = GetDraft();
        CHECK(committed != before);
        mWorkspace.Undo();
        CHECK(GetDraft() == before);
        mWorkspace.Redo();
        CHECK(GetDraft() == committed);
    }

    [[nodiscard]] QVector<QPointF> GetRoute(const QString& from, const QString& to)
    {
        return GetCanvas().GetReroutes().GetPoints(from, to);
    }

    /// Choose source in the context menu of an input port.
    void ConnectFromMenu(const QString& input, const QString& source)
    {
        bool hasChosen = false;
        QTimer::singleShot(0, &GetCanvas(), [&hasChosen, source]() {
            QMenu* menuOrNull = qobject_cast<QMenu*>(QApplication::activePopupWidget());
            if (menuOrNull == nullptr)
            {
                return;
            }
            QAction* choiceOrNull = nullptr;
            const QMenu* sourcesOrNull = menuOrNull->findChild<QMenu*>(QStringLiteral("renderGraphConnectPortMenu"));
            if (sourcesOrNull != nullptr)
            {
                for (QAction* action : sourcesOrNull->actions())
                {
                    if (action->data().toString() == source)
                    {
                        choiceOrNull = action;
                    }
                }
            }
            menuOrNull->close();
            if (choiceOrNull != nullptr)
            {
                hasChosen = true;
                choiceOrNull->trigger();
            }
        });
        const QPoint position = GetPort(input);
        QContextMenuEvent context(QContextMenuEvent::Mouse, position, GetCanvas().viewport()->mapToGlobal(position));
        QApplication::sendEvent(GetCanvas().viewport(), &context);
        REQUIRE(hasChosen == true);
    }

    /// Save a review picture when LUDUS_EDITOR_WIRE_PREVIEW_CAPTURE names a folder.
    void Capture(const QString& name)
    {
        const QString folder = qEnvironmentVariable("LUDUS_EDITOR_WIRE_PREVIEW_CAPTURE");
        if (folder.isEmpty() == false)
        {
            REQUIRE(QDir().mkpath(folder) == true);
            REQUIRE(mWorkspace.grab().save(QDir(folder).filePath(name + QStringLiteral(".png"))) == true);
        }
    }

    /// Save and validate the draft; the resource its exported image resolves to.
    [[nodiscard]] QString ValidateRoot()
    {
        REQUIRE(mWorkspace.Save() == true);
        QSignalSpy finished(&mWorkspace, &RendererWorkspace::JobFinished);
        REQUIRE(mWorkspace.Validate() == true);
        REQUIRE(finished.wait(VALIDATION_TIMEOUT_MILLISECONDS) == true);
        INFO(mWorkspace.GetLastResult().Message.toStdString());
        REQUIRE(mWorkspace.GetLastResult().IsSuccessful == true);
        return mWorkspace.GetLastResult()
            .Payload.value(QStringLiteral("plan"))
            .toObject()
            .value(QStringLiteral("roots"))
            .toArray()
            .first()
            .toObject()
            .value(QStringLiteral("resource"))
            .toString();
    }

    static constexpr QPoint FIRST_REROUTE{260, -60};
    static constexpr QPoint SECOND_REROUTE{260, 240};

private:
    [[nodiscard]] QString getPackage() const
    {
        return QDir(mProject.path()).filePath(QStringLiteral("graphs"));
    }

    void writePackage()
    {
        const QDir source(QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT "/tests/sdk_consumer/rg2/offscreen"));
        const QDir package(getPackage());
        REQUIRE(package.mkpath(QStringLiteral(".")) == true);
        for (const QString& file : {ROOT_GRAPH, LIBRARY_GRAPH})
        {
            REQUIRE(QFile::copy(source.filePath(file), package.filePath(file)) == true);
        }
        const QByteArray forward = QByteArrayLiteral(R"({
            "version":1,"id":"Forward","default":"Default","configurations":[{
            "id":"Default","inputs":[{"id":"color","type":"ColorTexture"}],
            "outputs":[{"id":"color","type":"ColorTexture","source":"input.color","required":false}],
            "nodes":[],"edges":[]}]})");
        QFile file(package.filePath(FORWARD_GRAPH));
        REQUIRE(file.open(QIODevice::WriteOnly) == true);
        REQUIRE(file.write(forward) == forward.size());
    }

    [[nodiscard]] QJsonObject getConfiguration()
    {
        QJsonObject graph;
        REQUIRE(GetDocument().GetGraph(ROOT_GRAPH, graph) == true);
        return graph.value(QStringLiteral("configurations")).toArray().first().toObject();
    }

    void authorGraph()
    {
        QJsonObject record = getConfiguration();
        QJsonArray nodes = record.value(QStringLiteral("nodes")).toArray();
        const QJsonArray sampleNodes = nodes;
        for (const QJsonValueConstRef value : sampleNodes)
        {
            // A second raster pass with its own targets gives the new source a distinct image.
            QJsonObject node = value.toObject();
            const QString id = node.value(QStringLiteral("id")).toString();
            const QString copy = id == QStringLiteral("color")    ? QStringLiteral("otherColor")
                                 : id == QStringLiteral("depth")  ? QStringLiteral("otherDepth")
                                 : id == QStringLiteral("raster") ? QStringLiteral("other")
                                                                  : QString();
            if (copy.isEmpty() == false)
            {
                node.insert(QStringLiteral("id"), copy);
                nodes.append(node);
            }
        }
        for (const QString& id : {QStringLiteral("first"), QStringLiteral("second"), QStringLiteral("relay")})
        {
            nodes.append(QJsonObject{{QStringLiteral("id"), id},
                                     {QStringLiteral("kind"), QStringLiteral("Subgraph")},
                                     {QStringLiteral("asset"), FORWARD_GRAPH},
                                     {QStringLiteral("configuration"), DEFAULT_CONFIGURATION}});
        }
        // The camera needs an exported image whichever source feeds the first input.
        nodes.append(QJsonObject{{QStringLiteral("id"), QStringLiteral("kept")},
                                 {QStringLiteral("kind"), QStringLiteral("Export")},
                                 {QStringLiteral("type"), QStringLiteral("ColorTexture")}});
        QJsonArray wires = record.value(QStringLiteral("edges")).toArray();
        REQUIRE(wires.last().toObject().value(QStringLiteral("to")).toString() == QStringLiteral("output.texture"));
        wires.removeLast();
        for (const QJsonObject& wire : {MakeWire(QStringLiteral("scene.scene"), QStringLiteral("other.scene")),
                                        MakeWire(QStringLiteral("camera.view"), QStringLiteral("other.view")),
                                        MakeWire(QStringLiteral("otherDepth.texture"), DEPTH_INPUT),
                                        MakeWire(QStringLiteral("otherColor.texture"), QStringLiteral("other.color")),
                                        MakeWire(FIRST_SOURCE, QStringLiteral("relay.color")),
                                        MakeWire(FIRST_SOURCE, FIRST_INPUT),
                                        MakeWire(SECOND_SOURCE, SECOND_INPUT),
                                        MakeWire(FIRST_INPUT, QStringLiteral("output.texture")),
                                        MakeWire(FIRST_SOURCE, QStringLiteral("kept.texture"))})
        {
            wires.append(wire);
        }
        record.insert(QStringLiteral("nodes"), nodes);
        record.insert(QStringLiteral("edges"), wires);
        QJsonObject graph;
        REQUIRE(GetDocument().GetGraph(ROOT_GRAPH, graph) == true);
        graph.insert(QStringLiteral("configurations"), QJsonArray{record});
        REQUIRE(GetDocument().SetText(ROOT_GRAPH, EncodeCanonicalJson(graph)) == RenderGraphDocumentStatus::Ok);
        // The dragged ports sit close together, so a 1024-pixel hosted desktop shows them all at 1:1.
        REQUIRE(GetDocument().MoveNodes(ROOT_GRAPH,
                                        DEFAULT_CONFIGURATION,
                                        {{QStringLiteral("other"), 0, 0},
                                         {QStringLiteral("first"), 360, 0},
                                         {QStringLiteral("second"), 360, 170},
                                         {QStringLiteral("output"), 720, 0},
                                         {QStringLiteral("kept"), -100, -400},
                                         {QStringLiteral("raster"), -400, -200},
                                         {QStringLiteral("relay"), -400, 240},
                                         {QStringLiteral("scene"), -1000, -300},
                                         {QStringLiteral("camera"), -700, -300},
                                         {QStringLiteral("color"), -1000, -100},
                                         {QStringLiteral("depth"), -1000, 100},
                                         {QStringLiteral("otherColor"), -1000, 300},
                                         {QStringLiteral("otherDepth"), -1000, 500}}) == RenderGraphDocumentStatus::Ok);
        REQUIRE(GetDocument().ReplaceWireRoutes(ROOT_GRAPH,
                                                DEFAULT_CONFIGURATION,
                                                {MakeRoute(FIRST_SOURCE, FIRST_INPUT, FIRST_REROUTE),
                                                 MakeRoute(SECOND_SOURCE, SECOND_INPUT, SECOND_REROUTE)}) ==
                RenderGraphDocumentStatus::Ok);
    }

    void showCanvas()
    {
        const QSize requestedSize(1200, 800);
        mWorkspace.resize(mWorkspace.screen() != nullptr
                              ? requestedSize.boundedTo(mWorkspace.screen()->availableGeometry().size())
                              : requestedSize);
        mWorkspace.show();
        for (const QString& name : {QStringLiteral("renderGraphProperties"), QStringLiteral("renderGraphTree")})
        {
            QWidget* panelOrNull = mWorkspace.findChild<QWidget*>(name);
            REQUIRE(panelOrNull != nullptr);
            panelOrNull->hide();
        }
        QCoreApplication::processEvents();
        GetCanvas().ResetZoom();
        GetCanvas().centerOn(
            (GetCanvas().GetPortPosition(DEPTH_INPUT, false) + GetCanvas().GetPortPosition(SECOND_INPUT, false)) / 2);
    }

    [[nodiscard]] bool doesPathJoin(const QGraphicsPathItem& item, const QString& from, const QString& to)
    {
        const QPainterPath path = item.path();
        return item.isVisible() == true && path.elementCount() > 1 &&
               QPointF(path.elementAt(0)) == GetCanvas().GetPortPosition(from, true) &&
               path.currentPosition() == GetCanvas().GetPortPosition(to, false);
    }

    [[nodiscard]] QVector<QGraphicsPathItem*> findMarkers()
    {
        QVector<QGraphicsPathItem*> markers;
        for (QGraphicsItem* item : GetCanvas().scene()->items())
        {
            QGraphicsPathItem* pathOrNull = qgraphicsitem_cast<QGraphicsPathItem*>(item);
            if (pathOrNull != nullptr && pathOrNull->isVisible() == true && pathOrNull->pen().isCosmetic() == true &&
                pathOrNull->pen().style() == Qt::DashLine)
            {
                markers.append(pathOrNull);
            }
        }
        return markers;
    }

    QTemporaryDir mProject;
    RendererWorkspace mWorkspace;
};
} // namespace

TEST_CASE("Crossing an occupied input previews its replacement but only a release commits one",
          "[editor][render-graph][canvas-editing][wire-replacement]")
{
    WireReplacementFixture fixture;
    const QByteArray original = fixture.GetDraft();
    const uint64 revision = fixture.GetDocument().GetRevision();
    const auto crossFirstInput = [&]() {
        fixture.Press(NEW_SOURCE);
        fixture.Move(fixture.GetPort(FIRST_INPUT));
        fixture.RequireReplacementPreview(FIRST_INPUT, FIRST_SOURCE, NEW_SOURCE);
        fixture.Move(fixture.GetEmptyPoint());
        fixture.RequireNoReplacementPreview();
        fixture.Move(fixture.GetPort(SECOND_INPUT));
        fixture.RequireReplacementPreview(SECOND_INPUT, SECOND_SOURCE, NEW_SOURCE);
        CHECK(fixture.GetDocument().GetRevision() == revision);
        CHECK(fixture.GetDraft() == original);
    };

    SECTION("release on the second input")
    {
        crossFirstInput();
        fixture.Release(fixture.GetPort(SECOND_INPUT));
        fixture.RequireNoReplacementPreview();
        fixture.RequireSource(FIRST_INPUT, FIRST_SOURCE);
        fixture.RequireSource(SECOND_INPUT, NEW_SOURCE);
        fixture.RequireOneUndo(original);
        fixture.GetWorkspace().Undo();
        fixture.RequireOriginal(original);
    }
    SECTION("return and release on the first input")
    {
        crossFirstInput();
        fixture.Move(fixture.GetPort(FIRST_INPUT));
        fixture.Release(fixture.GetPort(FIRST_INPUT));
        fixture.RequireSource(FIRST_INPUT, NEW_SOURCE);
        fixture.RequireSource(SECOND_INPUT, SECOND_SOURCE);
        fixture.RequireOneUndo(original);
        fixture.GetWorkspace().Undo();
        fixture.RequireOriginal(original);
    }
    SECTION("Escape after the crossing")
    {
        crossFirstInput();
        QTest::keyClick(&fixture.GetCanvas(), Qt::Key_Escape);
        fixture.RequireNoReplacementPreview();
        fixture.Release(fixture.GetPort(SECOND_INPUT));
        CHECK(fixture.GetDocument().GetRevision() == revision);
        fixture.RequireOriginal(original);
    }
}

TEST_CASE("A wire drag and the port menu commit the same replacement",
          "[editor][render-graph][canvas-editing][wire-replacement]")
{
    WireReplacementFixture fixture;
    const QByteArray original = fixture.GetDraft();

    fixture.Press(NEW_SOURCE);
    fixture.Move(fixture.GetPort(FIRST_INPUT));
    fixture.Release(fixture.GetPort(FIRST_INPUT));
    const QByteArray dragged = fixture.GetDraft();
    fixture.RequireSource(FIRST_INPUT, NEW_SOURCE);
    CHECK(fixture.IsWireDrawn(FIRST_SOURCE, FIRST_INPUT) == false);
    CHECK(fixture.GetRoute(SECOND_SOURCE, SECOND_INPUT) ==
          QVector<QPointF>{QPointF(WireReplacementFixture::SECOND_REROUTE)});
    fixture.GetWorkspace().Undo();
    fixture.RequireOriginal(original);

    fixture.ConnectFromMenu(FIRST_INPUT, NEW_SOURCE);
    CHECK(fixture.GetDraft() == dragged);
    fixture.RequireSource(FIRST_INPUT, NEW_SOURCE);
    CHECK(fixture.IsWireDrawn(FIRST_SOURCE, FIRST_INPUT) == false);
    fixture.GetWorkspace().Undo();
    fixture.RequireOriginal(original);
    fixture.GetWorkspace().Redo();
    CHECK(fixture.GetDraft() == dragged);
    fixture.RequireSource(FIRST_INPUT, NEW_SOURCE);
    CHECK(fixture.ValidateRoot().toStdString() == "Main/otherColor");
}

TEST_CASE("A release edits the input under it when the last hover was elsewhere",
          "[editor][render-graph][canvas-editing][wire-replacement]")
{
    WireReplacementFixture fixture;
    const QByteArray original = fixture.GetDraft();
    const uint64 revision = fixture.GetDocument().GetRevision();
    const auto hoverFirstInput = [&]() {
        fixture.Press(NEW_SOURCE);
        fixture.Move(fixture.GetPort(FIRST_INPUT));
        fixture.RequireReplacementPreview(FIRST_INPUT, FIRST_SOURCE, NEW_SOURCE);
    };

    SECTION("another compatible input")
    {
        hoverFirstInput();
        fixture.Release(fixture.GetPort(SECOND_INPUT));
        const QByteArray released = fixture.GetDraft();
        fixture.RequireSource(FIRST_INPUT, FIRST_SOURCE);
        fixture.RequireSource(SECOND_INPUT, NEW_SOURCE);
        fixture.RequireOneUndo(original);
        fixture.GetWorkspace().Undo();
        fixture.RequireOriginal(original);

        hoverFirstInput();
        fixture.Move(fixture.GetPort(SECOND_INPUT));
        fixture.Release(fixture.GetPort(SECOND_INPUT));
        CHECK(fixture.GetDraft() == released);
    }
    SECTION("an incompatible input")
    {
        hoverFirstInput();
        fixture.Release(fixture.GetPort(DEPTH_INPUT));
        fixture.RequireNoReplacementPreview();
        CHECK(fixture.GetDocument().GetRevision() == revision);
        fixture.RequireOriginal(original);
        // The hint left with the drag, so the canvas itself must say why nothing changed.
        const QString problem = fixture.GetCanvas().GetNavigationProblem();
        INFO(problem.toStdString());
        CHECK(problem.contains(QStringLiteral("DepthTexture")) == true);
        QLabel* noticeOrNull = fixture.GetCanvas().findChild<QLabel*>(QStringLiteral("renderGraphNavigationNotice"));
        REQUIRE(noticeOrNull != nullptr);
        CHECK(noticeOrNull->isVisible() == true);
        REQUIRE(fixture.GetCanvas().GetMinimap().isVisible() == true);
        CHECK(noticeOrNull->geometry().intersects(fixture.GetCanvas().GetMinimap().geometry()) == false);
        fixture.Capture(QStringLiteral("rejected-release"));

        // The next accepted connection clears it.
        fixture.ConnectFromMenu(FIRST_INPUT, NEW_SOURCE);
        fixture.RequireSource(FIRST_INPUT, NEW_SOURCE);
        CHECK(fixture.GetCanvas().GetNavigationProblem().isEmpty() == true);
        CHECK(noticeOrNull->isVisible() == false);
    }
}

TEST_CASE("Panning under a wire drag updates the pending replacement before the pointer moves",
          "[editor][render-graph][canvas-editing][wire-replacement]")
{
    WireReplacementFixture fixture;
    const QByteArray original = fixture.GetDraft();
    const uint64 revision = fixture.GetDocument().GetRevision();
    const QPoint pointer = fixture.GetPort(FIRST_INPUT);
    fixture.Press(NEW_SOURCE);
    fixture.Move(pointer);
    fixture.RequireReplacementPreview(FIRST_INPUT, FIRST_SOURCE, NEW_SOURCE);

    SECTION("a second occupied input moves under the pointer")
    {
        fixture.Pan(pointer, pointer - fixture.GetPort(SECOND_INPUT));
        REQUIRE((fixture.GetPort(SECOND_INPUT) - pointer).manhattanLength() <= 1);
        fixture.RequireReplacementPreview(SECOND_INPUT, SECOND_SOURCE, NEW_SOURCE);
        fixture.Capture(QStringLiteral("panned-under-pointer"));
        CHECK(fixture.GetDocument().GetRevision() == revision);
        fixture.Release(pointer);
        fixture.RequireNoReplacementPreview();
        fixture.RequireSource(FIRST_INPUT, FIRST_SOURCE);
        fixture.RequireSource(SECOND_INPUT, NEW_SOURCE);
        fixture.RequireOneUndo(original);
        fixture.GetWorkspace().Undo();
        fixture.RequireOriginal(original);
    }
    SECTION("empty canvas moves under the pointer")
    {
        fixture.Pan(pointer, pointer - fixture.GetEmptyPoint());
        REQUIRE(fixture.GetCanvas().FindNodeAt(pointer).isEmpty() == true);
        fixture.RequireNoReplacementPreview();
        CHECK(fixture.GetHint().isEmpty() == false);
        // Releasing here offers new nodes. Observe the request without opening that list.
        QObject::disconnect(&fixture.GetCanvas(), &RenderGraphCanvas::ConnectQuickAddRequested, nullptr, nullptr);
        QSignalSpy quickAdd(&fixture.GetCanvas(), &RenderGraphCanvas::ConnectQuickAddRequested);
        fixture.Release(pointer);
        CHECK(quickAdd.count() == 1);
        CHECK(fixture.GetDocument().GetRevision() == revision);
        fixture.RequireOriginal(original);
    }
    SECTION("an incompatible input moves under the pointer")
    {
        fixture.Pan(pointer, pointer - fixture.GetPort(DEPTH_INPUT));
        REQUIRE((fixture.GetPort(DEPTH_INPUT) - pointer).manhattanLength() <= 1);
        fixture.RequireNoReplacementPreview();
        CHECK(fixture.GetHint().contains(QStringLiteral("DepthTexture")) == true);
        fixture.Release(pointer);
        CHECK(fixture.GetDocument().GetRevision() == revision);
        fixture.RequireOriginal(original);
    }
    SECTION("a cue hidden by leaving the canvas stays hidden")
    {
        QEvent departure(QEvent::Leave);
        QApplication::sendEvent(fixture.GetCanvas().viewport(), &departure);
        fixture.Pan(pointer, pointer - fixture.GetPort(SECOND_INPUT));
        fixture.RequireNoReplacementPreview();
        CHECK(fixture.GetHint().isEmpty() == true);
        QTest::keyClick(&fixture.GetCanvas(), Qt::Key_Escape);
        fixture.Release(pointer);
        fixture.RequireOriginal(original);
    }
}

TEST_CASE("Reconnecting a replaced source keeps an unrelated later edit",
          "[editor][render-graph][canvas-editing][wire-replacement]")
{
    WireReplacementFixture fixture;
    RendererWorkspace& workspace = fixture.GetWorkspace();
    RenderGraphCanvas& canvas = fixture.GetCanvas();
    const auto dropOnFirstInput = [&](const QString& current, const QString& proposed) {
        fixture.Press(proposed);
        fixture.Move(fixture.GetPort(FIRST_INPUT));
        fixture.RequireReplacementPreview(FIRST_INPUT, current, proposed);
        fixture.Release(fixture.GetPort(FIRST_INPUT));
    };
    dropOnFirstInput(FIRST_SOURCE, NEW_SOURCE);
    const QPoint newReroute(270, 60);
    REQUIRE(fixture.GetDocument().ReplaceWireRoutes(
                ROOT_GRAPH,
                DEFAULT_CONFIGURATION,
                {MakeRoute(NEW_SOURCE, FIRST_INPUT, newReroute),
                 MakeRoute(SECOND_SOURCE, SECOND_INPUT, WireReplacementFixture::SECOND_REROUTE)}) ==
            RenderGraphDocumentStatus::Ok);
    canvas.Rebuild();

    // Drag an unrelated card by its header and leave that edit in place.
    const QString unrelated = QStringLiteral("second");
    const QPointF before = canvas.GetNodePosition(unrelated);
    const QPoint header = canvas.mapFromScene(before + QPointF(60, 12));
    REQUIRE(canvas.FindNodeAt(header) == unrelated);
    QTest::mousePress(canvas.viewport(), Qt::LeftButton, Qt::NoModifier, header);
    fixture.Move(header + QPoint(0, 40));
    fixture.Release(header + QPoint(0, 40));
    const QPointF moved = canvas.GetNodePosition(unrelated);
    REQUIRE(moved != before);
    const QByteArray beforeReconnect = fixture.GetDraft();

    // The original source's card is off to the left, so bring both ends of the wire into view.
    canvas.centerOn((canvas.GetPortPosition(FIRST_SOURCE, true) + canvas.GetPortPosition(FIRST_INPUT, false)) / 2);
    dropOnFirstInput(NEW_SOURCE, FIRST_SOURCE);
    fixture.RequireSource(FIRST_INPUT, FIRST_SOURCE);
    CHECK(canvas.GetNodePosition(unrelated) == moved);
    const QByteArray reconnected = fixture.GetDraft();

    workspace.Undo();
    CHECK(fixture.GetDraft() == beforeReconnect);
    fixture.RequireSource(FIRST_INPUT, NEW_SOURCE);
    CHECK(fixture.GetRoute(NEW_SOURCE, FIRST_INPUT) == QVector<QPointF>{QPointF(newReroute)});
    CHECK(canvas.GetNodePosition(unrelated) == moved);

    workspace.Redo();
    CHECK(fixture.GetDraft() == reconnected);
    CHECK(canvas.GetNodePosition(unrelated) == moved);
    CHECK(fixture.ValidateRoot().toStdString() == "Main/color");
}
