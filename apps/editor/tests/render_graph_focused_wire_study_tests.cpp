#include "internal/render_graph_canvas.h"
#include "internal/renderer_workspace.h"

#include <ludus/foundation/base/types.h>

#include <catch2/catch_test_macros.hpp>

#include <QAction>
#include <QApplication>
#include <QCoreApplication>
#include <QDebug>
#include <QDialog>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QGraphicsEllipseItem>
#include <QGraphicsPathItem>
#include <QGraphicsScene>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLineF>
#include <QList>
#include <QMouseEvent>
#include <QPainterPath>
#include <QPen>
#include <QPolygonF>
#include <QTemporaryDir>
#include <QTest>
#include <QVBoxLayout>
#include <QVector>
#include <QWheelEvent>

#include <algorithm>

using namespace ludus::editor;
using namespace ludus::foundation;

namespace
{
constexpr float64 OVERVIEW_ZOOM = 0.8;
constexpr float64 EDITING_ZOOM = 1;
const QPointF VIEW_CENTRE_SCENE(555, 250);
const QSize WORKSPACE_SIZE(1200, 760);

QString GetFixtureName()
{
    return QStringLiteral("crossings.lurender.json");
}

void OpenFixture(RendererWorkspace& inoutWorkspace, const QTemporaryDir& project)
{
    REQUIRE(project.isValid() == true);
    const QDir source(QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT "/apps/editor/tests/fixtures/focused-wire-study"));
    const QDir destination(project.path());
    for (const QString& file : {GetFixtureName(), QStringLiteral("forward-color.lurender.json")})
    {
        REQUIRE(QFile::copy(source.filePath(file), destination.filePath(file)) == true);
    }
    inoutWorkspace.SetProject(project.path(), 1);
    inoutWorkspace.SetLivePreview(false);
    REQUIRE(inoutWorkspace.OpenGraph(destination.filePath(GetFixtureName())) == true);
    inoutWorkspace.SetChromeVisible(false);
    inoutWorkspace.setFixedSize(WORKSPACE_SIZE);
}

void RestoreView(RenderGraphCanvas& inoutCanvas, float64 zoom)
{
    REQUIRE(inoutCanvas.RestoreViewState({{}, VIEW_CENTRE_SCENE, zoom, RenderGraphTraceDirection::None, {}}) == true);
    QCoreApplication::processEvents();
}

QGraphicsPathItem& FindWire(const RenderGraphCanvas& canvas, const QString& source)
{
    for (QGraphicsItem* item : canvas.scene()->items())
    {
        QGraphicsPathItem* pathOrNull = qgraphicsitem_cast<QGraphicsPathItem*>(item);
        if (pathOrNull != nullptr && pathOrNull->toolTip().startsWith(source + QStringLiteral(" → ")) == true)
        {
            return *pathOrNull;
        }
    }
    FAIL("Missing wire from " << source.toStdString());
    Q_UNREACHABLE();
}

QGraphicsEllipseItem& FindInputPort(const RenderGraphCanvas& canvas, const QString& endpoint)
{
    const QPointF inputPositionScene = canvas.GetPortPosition(endpoint, false);
    for (QGraphicsItem* item : canvas.scene()->items())
    {
        QGraphicsEllipseItem* portOrNull = qgraphicsitem_cast<QGraphicsEllipseItem*>(item);
        if (portOrNull != nullptr && portOrNull->mapToScene(portOrNull->rect().center()) == inputPositionScene &&
            portOrNull->toolTip().startsWith(endpoint + QStringLiteral(" : ")) == true)
        {
            return *portOrNull;
        }
    }
    FAIL("Missing input port " << endpoint.toStdString());
    Q_UNREACHABLE();
}

QList<QPointF> FindCrossings(const QPainterPath& first, const QPainterPath& second)
{
    REQUIRE(first.isEmpty() == false);
    REQUIRE(second.isEmpty() == false);
    const QPolygonF firstPolyline = first.toSubpathPolygons().first();
    const QPolygonF secondPolyline = second.toSubpathPolygons().first();
    QList<QPointF> crossings;
    for (qsizetype index = 1; index < firstPolyline.size(); ++index)
    {
        const QLineF firstSegment(firstPolyline.at(index - 1), firstPolyline.at(index));
        for (qsizetype other = 1; other < secondPolyline.size(); ++other)
        {
            const QLineF secondSegment(secondPolyline.at(other - 1), secondPolyline.at(other));
            QPointF crossing;
            if (firstSegment.intersects(secondSegment, &crossing) == QLineF::BoundedIntersection)
            {
                crossings.append(crossing);
            }
        }
    }
    return crossings;
}

void MovePointer(RenderGraphCanvas& inoutCanvas, QPoint positionPixel)
{
    QWidget* viewport = inoutCanvas.viewport();
    QMouseEvent event(QEvent::MouseMove,
                      QPointF(positionPixel),
                      QPointF(viewport->mapToGlobal(positionPixel)),
                      Qt::NoButton,
                      Qt::NoButton,
                      Qt::NoModifier);
    static_cast<void>(QCoreApplication::sendEvent(viewport, &event));
}

QJsonArray ReadRoutes(const QByteArray& draft)
{
    return QJsonDocument::fromJson(draft)
        .object()
        .value(QStringLiteral("configurations"))
        .toArray()
        .first()
        .toObject()
        .value(QStringLiteral("layout"))
        .toObject()
        .value(QStringLiteral("routes"))
        .toArray();
}
} // namespace

TEST_CASE("focused wire study fixture preserves crossings, hit order and saved routes",
          "[editor][render-graph][focused-wire-study]")
{
    QTemporaryDir project;
    RendererWorkspace workspace({});
    OpenFixture(workspace, project);
    workspace.show();
    QCoreApplication::processEvents();
    const QWidget* propertiesOrNull = workspace.findChild<QWidget*>(QStringLiteral("renderGraphProperties"));
    REQUIRE(propertiesOrNull != nullptr);
    CHECK(propertiesOrNull->isVisible() == false);

    RenderGraphCanvas& canvas = workspace.GetCanvas();
    RenderGraphDocument& document = workspace.GetDocument();
    QAction* downstreamOrNull = canvas.findChild<QAction*>(QStringLiteral("renderGraphTraceDownstream"));
    REQUIRE(downstreamOrNull != nullptr);
    const QString file = GetFixtureName();
    const QByteArray originalDraft = document.GetDraft(file);
    const QJsonArray routes = ReadRoutes(originalDraft);
    REQUIRE(routes.size() == 2);
    const QString upperSource = QStringLiteral("upper.texture");
    const QString lowerSource = QStringLiteral("lower.texture");
    const QString controlSource = QStringLiteral("neutral.color");
    const QGraphicsPathItem& upper = FindWire(canvas, upperSource);
    const QGraphicsPathItem& lower = FindWire(canvas, lowerSource);
    const QGraphicsPathItem& control = FindWire(canvas, controlSource);
    CHECK(upper.toolTip().contains(QStringLiteral(" → warm.color")) == true);
    CHECK(lower.toolTip().contains(QStringLiteral(" → cool.color")) == true);
    CHECK(control.toolTip().contains(QStringLiteral(" → referenceOut.texture")) == true);

    const QPainterPath upperPath = upper.path();
    const QPainterPath lowerPath = lower.path();
    const QPainterPath controlPath = control.path();
    const QList<QPointF> crossings = FindCrossings(upperPath, lowerPath);
    REQUIRE(crossings.size() >= 2);
    const QPointF ordinaryCrossingScene = crossings.first();
    const QPointF nearPortCrossingScene = crossings.last();
    const QPointF warmInputScene = canvas.GetPortPosition(QStringLiteral("warm.color"), false);
    constexpr float64 PORT_NEIGHBOURHOOD_RADIUS_SCENE = 40;
    CHECK(QLineF(ordinaryCrossingScene, warmInputScene).length() > PORT_NEIGHBOURHOOD_RADIUS_SCENE);
    CHECK(QLineF(nearPortCrossingScene, warmInputScene).length() < PORT_NEIGHBOURHOOD_RADIUS_SCENE);
    CHECK(FindCrossings(upperPath, controlPath).isEmpty() == true);
    CHECK(FindCrossings(lowerPath, controlPath).isEmpty() == true);

    for (float64 zoom : {EDITING_ZOOM, OVERVIEW_ZOOM})
    {
        CAPTURE(zoom);
        RestoreView(canvas, zoom);
        const QPoint lowerOnlyPixel = canvas.mapFromScene(lowerPath.pointAtPercent(0.1));
        const QPoint hoverPixel = canvas.mapFromScene(canvas.GetPortPosition(upperSource, true));
        REQUIRE(canvas.viewport()->rect().contains(lowerOnlyPixel) == true);
        REQUIRE(canvas.viewport()->rect().contains(hoverPixel) == true);
        REQUIRE(canvas.viewport()->rect().contains(canvas.mapFromScene(warmInputScene)) == true);
        REQUIRE(canvas.viewport()->rect().contains(
                    canvas.mapFromScene(canvas.GetPortPosition(QStringLiteral("cool.color"), false))) == true);
        const QPoint backgroundPixel = canvas.viewport()->rect().topLeft();
        MovePointer(canvas, backgroundPixel);
        const float64 restOpacity = control.opacity();
        MovePointer(canvas, hoverPixel);
        const QGraphicsEllipseItem& focusedInput = FindInputPort(canvas, QStringLiteral("warm.color"));
        const QGraphicsEllipseItem& otherInput = FindInputPort(canvas, QStringLiteral("cool.color"));
        CHECK(focusedInput.pen().widthF() > otherInput.pen().widthF());
        CHECK(upper.opacity() > lower.opacity());
        CHECK(control.opacity() < restOpacity);
        MovePointer(canvas, backgroundPixel);

        // Paint order follows focus, while the first authored wire still receives the overlapping click.
        for (QPointF crossingScene : {ordinaryCrossingScene, nearPortCrossingScene})
        {
            QTest::mouseClick(canvas.viewport(), Qt::LeftButton, Qt::NoModifier, lowerOnlyPixel);
            REQUIRE(lower.data(0).toBool() == true);
            REQUIRE(lower.zValue() > upper.zValue());
            const QPoint crossingPixel = canvas.mapFromScene(crossingScene);
            REQUIRE(canvas.viewport()->rect().contains(crossingPixel) == true);
            QTest::mouseClick(canvas.viewport(), Qt::LeftButton, Qt::NoModifier, crossingPixel);
            CHECK(upper.data(0).toBool() == true);
            CHECK(lower.data(0).toBool() == false);
        }
        QTest::keyClick(&canvas, Qt::Key_Escape);

        canvas.SelectNode(QStringLiteral("upper"));
        REQUIRE(downstreamOrNull->isEnabled() == true);
        downstreamOrNull->trigger();
        CHECK(canvas.CaptureViewState().Trace == RenderGraphTraceDirection::Downstream);
        const QPoint centrePixel = canvas.viewport()->rect().center();
        constexpr int32 ANGLE_DELTA_PER_WHEEL_STEP = 120;
        QWheelEvent wheel(QPointF(centrePixel),
                          QPointF(canvas.viewport()->mapToGlobal(centrePixel)),
                          {},
                          QPoint(0, ANGLE_DELTA_PER_WHEEL_STEP),
                          Qt::NoButton,
                          Qt::NoModifier,
                          Qt::NoScrollPhase,
                          false);
        static_cast<void>(QCoreApplication::sendEvent(canvas.viewport(), &wheel));
        CHECK(canvas.CaptureViewState().Zoom > zoom);
        CHECK(canvas.CaptureViewState().Trace == RenderGraphTraceDirection::Downstream);
        CHECK(FindWire(canvas, QStringLiteral("warm.color")).opacity() > lower.opacity());
        CHECK(upper.path() == upperPath);
        CHECK(lower.path() == lowerPath);
        CHECK(control.path() == controlPath);
        CHECK(document.GetDraft(file) == originalDraft);
        CHECK(document.CanUndo() == false);
        QTest::keyClick(&canvas, Qt::Key_Escape);
        QTest::keyClick(&canvas, Qt::Key_Escape);
    }

    // Disconnect the uncrossed branch using the production gesture and persist the remaining layout.
    RestoreView(canvas, EDITING_ZOOM);
    QTest::mouseClick(canvas.viewport(),
                      Qt::LeftButton,
                      Qt::NoModifier,
                      canvas.mapFromScene(controlPath.pointAtPercent(0.5)));
    REQUIRE(control.data(0).toBool() == true);
    QTest::keyClick(&canvas, Qt::Key_Delete);
    REQUIRE(document.GetDraft(file) != originalDraft);
    CHECK(ReadRoutes(document.GetDraft(file)) == routes);
    REQUIRE(document.CanUndo() == true);
    QStringList saved;
    REQUIRE(document.Save(saved) == RenderGraphDocumentStatus::Ok);
    QFile persisted(project.filePath(file));
    REQUIRE(persisted.open(QIODevice::ReadOnly) == true);
    CHECK(ReadRoutes(persisted.readAll()) == routes);
    workspace.Undo();
    CHECK(document.GetDraft(file) == originalDraft);
}

// Thanks to Jianu et al., "VisUnit: Literate Visualisation Studies Assembled from Reusable Test-Suites",
// CHI 2025, §§4.1–4.2 (https://doi.org/10.1145/3706598.3713104), for keeping benchmark data and
// tasks independent of the visualization. The moderator scores the prompts beside the copied graph.
TEST_CASE("open focused wire baseline for an author pilot", "[.focused-wire-pilot]")
{
    const QString zoomPercent = qEnvironmentVariable("LUDUS_FOCUSED_WIRE_STUDY_ZOOM", QStringLiteral("100"));
    REQUIRE((zoomPercent == QStringLiteral("100") || zoomPercent == QStringLiteral("80")));
    const float64 zoom = zoomPercent == QStringLiteral("100") ? EDITING_ZOOM : OVERVIEW_ZOOM;
    QTemporaryDir project;
    QDialog window;
    window.setWindowTitle(QStringLiteral("Focused wire study"));
    QVBoxLayout layout(&window);
    layout.setContentsMargins(0, 0, 0, 0);
    RendererWorkspace workspace({}, &window);
    layout.addWidget(&workspace);
    OpenFixture(workspace, project);
    window.show();
    QCoreApplication::processEvents();
    RestoreView(workspace.GetCanvas(), zoom);
    static_cast<void>(window.exec());
}

TEST_CASE("measure focused wire hover and repaint cost", "[.focused-wire-cost]")
{
    QTemporaryDir project;
    RendererWorkspace workspace({});
    OpenFixture(workspace, project);
    workspace.show();
    QCoreApplication::processEvents();
    RenderGraphCanvas& canvas = workspace.GetCanvas();
    REQUIRE(canvas.viewport()->isVisible() == true);
    REQUIRE(canvas.viewport()->updatesEnabled() == true);
    constexpr int32 WARMUP_COUNT = 20;
    constexpr int32 SAMPLE_COUNT = 200;
    constexpr int32 PERCENTILE_95_INDEX = 189;
    constexpr float64 NANOSECONDS_PER_MICROSECOND = 1000;
    for (float64 zoom : {EDITING_ZOOM, OVERVIEW_ZOOM})
    {
        RestoreView(canvas, zoom);
        const QPoint upperPixel = canvas.mapFromScene(canvas.GetPortPosition(QStringLiteral("upper.texture"), true));
        const QPoint lowerPixel = canvas.mapFromScene(canvas.GetPortPosition(QStringLiteral("lower.texture"), true));
        const QGraphicsPathItem& upper = FindWire(canvas, QStringLiteral("upper.texture"));
        const QGraphicsPathItem& lower = FindWire(canvas, QStringLiteral("lower.texture"));
        REQUIRE(canvas.viewport()->rect().contains(upperPixel) == true);
        REQUIRE(canvas.viewport()->rect().contains(lowerPixel) == true);
        QVector<int64> samples;
        samples.reserve(SAMPLE_COUNT);
        QElapsedTimer timer;
        for (int32 sample = -WARMUP_COUNT; sample < SAMPLE_COUNT; ++sample)
        {
            const bool isUpper = sample % 2 == 0;
            timer.start();
            MovePointer(canvas, isUpper == true ? upperPixel : lowerPixel);
            canvas.viewport()->repaint();
            const int64 elapsed = timer.nsecsElapsed();
            const QGraphicsPathItem& focused = isUpper == true ? upper : lower;
            const QGraphicsPathItem& distractor = isUpper == true ? lower : upper;
            REQUIRE(focused.opacity() > distractor.opacity());
            if (sample >= 0)
            {
                samples.append(elapsed);
            }
        }
        std::sort(samples.begin(), samples.end());
        qInfo() << "focused-wire hover and synchronous repaint"
                << "platform" << QApplication::platformName() << "zoom" << zoom << "samples" << samples.size()
                << "median_us"
                << (static_cast<float64>(samples.at(SAMPLE_COUNT / 2 - 1)) +
                    static_cast<float64>(samples.at(SAMPLE_COUNT / 2))) /
                       (2 * NANOSECONDS_PER_MICROSECOND)
                << "p95_us" << static_cast<float64>(samples.at(PERCENTILE_95_INDEX)) / NANOSECONDS_PER_MICROSECOND;
    }
}
