// RG3b node canvas: drag gestures, link pre-checks, removal and Subgraph navigation over the
// shared RenderGraphDocument operations. Offscreen widgets prove canvas/document wiring and
// undo; GPU output is covered separately by render_graph_preview_tests.cpp.
#include "internal/code_document_tab.h"
#include "internal/code_editor.h"
#include "internal/code_editor_area.h"
#include "internal/code_navigation.h"
#include "internal/code_references_window.h"
#include "internal/error_list.h"
#include "internal/render_graph_build_settings.h"
#include "internal/render_graph_canvas.h"
#include "internal/render_graph_canvas_feedback.h"
#include "internal/render_graph_document.h"
#include "internal/render_graph_pipeline.h"
#include "internal/render_graph_preview_sources.h"
#include "internal/render_graph_shader_assistance.h"
#include "internal/render_graph_shader_target_window.h"
#include "internal/render_graph_shader_usages.h"
#include "internal/render_graph_shader_usages_window.h"
#include "internal/renderer_workspace.h"
#include "internal/theme_colour.h"
#include "internal/world_workspace.h"
#include "mouse_fixture.h"

#include <ludus/foundation/base/core.h>
#include <ludus/foundation/base/types.h>

#include <catch2/catch_test_macros.hpp>

#include <QAbstractButton>
#include <QAbstractItemModel>
#include <QAbstractItemView>
#include <QAction>
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QContextMenuEvent>
#include <QCoreApplication>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QDoubleSpinBox>
#include <QElapsedTimer>
#include <QEvent>
#include <QEventLoop>
#include <QFile>
#include <QGraphicsEllipseItem>
#include <QGraphicsRectItem>
#include <QGraphicsScene>
#include <QGroupBox>
#include <QInputDialog>
#include <QJsonArray>
#include <QJsonDocument>
#include <QKeySequence>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QMessageBox>
#include <QModelIndex>
#include <QNativeGestureEvent>
#include <QPlainTextEdit>
#include <QPointer>
#include <QPointingDevice>
#include <QPushButton>
#include <QScrollArea>
#include <QSignalSpy>
#include <QSpinBox>
#include <QStandardPaths>
#include <QTabWidget>
#include <QTableWidget>
#include <QTemporaryDir>
#include <QTest>
#include <QTextBlock>
#include <QTextCursor>
#include <QTextDocument>
#include <QTimer>
#include <QToolBar>
#include <QVBoxLayout>
#include <QWheelEvent>

#include <limits>

using namespace ludus::editor;
using namespace ludus::foundation;
namespace
{
constexpr int32 JOB_TIMEOUT_MILLISECONDS = 60000;
[[nodiscard]] LUDUS_INLINE QString GetRootGraph()
{
    return QStringLiteral("main.lurender.json");
}
[[nodiscard]] LUDUS_INLINE QString GetLibrary()
{
    return QStringLiteral("rasterize.lurender.json");
}
[[nodiscard]] LUDUS_INLINE QString GetDefaultConfiguration()
{
    return QStringLiteral("Default");
}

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

/// Copy the checked-in RG2 offscreen package (no authored layout) into project/graphs.
QString MakePackage(const QTemporaryDir& project)
{
    const QDir source(QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT "/tests/sdk_consumer/rg2/offscreen"));
    const QString package = QDir(project.path()).filePath(QStringLiteral("graphs"));
    for (const QString& file : {GetRootGraph(),
                                GetLibrary(),
                                QStringLiteral("main_shaders/color.slang"),
                                QStringLiteral("main_shaders/depth.slang"),
                                QStringLiteral("main_shaders/geometry.slang")})
    {
        WriteFile(QDir(package).filePath(file), ReadFile(source.filePath(file)));
    }
    QByteArray manifest = ReadFile(source.filePath(QStringLiteral("main.lushader.json.in")));
    manifest.replace("@RG2_TEST_PROFILES@", "[\"metal\", \"wgsl\"]");
    WriteFile(QDir(package).filePath(QStringLiteral("main.lushader.json")), manifest);
    return package;
}

QString FindPython()
{
    return QString::fromUtf8(LUDUS_TEST_PYTHON);
}

// File and configuration are distinct named identities.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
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

/// Authored record of a node in the root graph's default configuration, or an empty object.
QJsonObject FindNode(const RenderGraphDocument& document, const QString& identity)
{
    for (const QJsonValueConstRef value :
         GetConfiguration(document, GetRootGraph(), GetDefaultConfiguration()).value(QStringLiteral("nodes")).toArray())
    {
        if (value.toObject().value(QStringLiteral("id")).toString() == identity)
        {
            return value.toObject();
        }
    }
    return {};
}

/// Authored layout position of a node, or false when it has none.
bool GetLayout(const RenderGraphDocument& document, const QString& node, QPoint& outPosition)
{
    const QJsonArray positions = GetConfiguration(document, GetRootGraph(), GetDefaultConfiguration())
                                     .value(QStringLiteral("layout"))
                                     .toObject()
                                     .value(QStringLiteral("positions"))
                                     .toArray();
    for (const QJsonValueConstRef position : positions)
    {
        if (position.toObject().value(QStringLiteral("node")).toString() == node)
        {
            outPosition = {position.toObject().value(QStringLiteral("x")).toInt(),
                           position.toObject().value(QStringLiteral("y")).toInt()};
            return true;
        }
    }
    return false;
}

bool HasEdge(const RenderGraphDocument& document, const QString& from, const QString& to)
{
    const QJsonArray edges =
        GetConfiguration(document, GetRootGraph(), GetDefaultConfiguration()).value(QStringLiteral("edges")).toArray();
    for (const QJsonValueConstRef edge : edges)
    {
        if (edge.toObject().value(QStringLiteral("from")).toString() == from &&
            edge.toObject().value(QStringLiteral("to")).toString() == to)
        {
            return true;
        }
    }
    return false;
}

QPoint ToViewport(const RenderGraphCanvas& canvas, QPointF scenePosition)
{
    return canvas.mapFromScene(scenePosition);
}
} // namespace

TEST_CASE("shared size policies edit through Properties and canvas with undo", "[editor][render-graph][render-size]")
{
    QTemporaryDir project;
    const QString package = MakePackage(project);
    RendererWorkspace workspace({});
    workspace.SetProject(project.path(), 1);
    REQUIRE(workspace.OpenGraph(QDir(package).filePath(GetRootGraph())) == true);
    workspace.SetLivePreview(false);
    QComboBox* kinds = workspace.findChild<QComboBox*>(QStringLiteral("renderGraphNewKind"));
    QPushButton* add = workspace.findChild<QPushButton*>(QStringLiteral("renderGraphAddNode"));
    REQUIRE(kinds != nullptr);
    REQUIRE(add != nullptr);
    kinds->setCurrentText(QStringLiteral("RenderSize"));
    add->click();
    QString identity = QStringLiteral("rendersize");
    bool shouldUseCanvas = false;
    SECTION("size in Properties") {}
    SECTION("target in Properties")
    {
        identity = QStringLiteral("color");
    }
    SECTION("size on canvas")
    {
        shouldUseCanvas = true;
    }
    SECTION("target on canvas")
    {
        identity = QStringLiteral("color");
        shouldUseCanvas = true;
    }
    REQUIRE(workspace.SelectNode(GetRootGraph(), GetDefaultConfiguration(), identity) == true);
    INFO(identity.toUtf8().constData());
    INFO(shouldUseCanvas);
    const bool isSizeNode = identity == QStringLiteral("rendersize");
    const QString source = isSizeNode == true ? QStringLiteral("Texture") : QStringLiteral("RenderSize");
    const QString port = identity + (isSizeNode == true ? QStringLiteral(".texture") : QStringLiteral(".size"));
    const auto exercise = [&workspace, &identity, &source, &port](QWidget& inoutFields) {
        QSpinBox* width = inoutFields.findChild<QSpinBox*>(QStringLiteral("renderGraphExtentWidth"));
        REQUIRE(width != nullptr);
        width->setValue(97);
        Q_EMIT width->editingFinished();
        QSpinBox* height = inoutFields.findChild<QSpinBox*>(QStringLiteral("renderGraphExtentHeight"));
        REQUIRE(height != nullptr);
        height->setValue(65);
        Q_EMIT height->editingFinished();
        const QJsonArray nodes = GetConfiguration(workspace.GetDocument(), GetRootGraph(), GetDefaultConfiguration())
                                     .value(QStringLiteral("nodes"))
                                     .toArray();
        for (const QJsonValueConstRef node : nodes)
        {
            if (node.toObject().value(QStringLiteral("id")).toString() == identity)
            {
                CHECK(node.toObject().value(QStringLiteral("extent")).toArray() == QJsonArray{97, 65});
            }
        }
        QComboBox* mode = inoutFields.findChild<QComboBox*>(QStringLiteral("renderGraphExtentMode"));
        REQUIRE(mode != nullptr);
        if (identity == QStringLiteral("rendersize"))
        {
            const uint64 beforeScale = workspace.GetDocument().GetRevision();
            mode->setCurrentText(QStringLiteral("Half view"));
            Q_EMIT mode->activated(mode->currentIndex());
            CHECK(workspace.GetDocument().GetRevision() == beforeScale + 1);
            CHECK(workspace.GetDocument().GetDraft(GetRootGraph()).contains("View") == true);
            CHECK(workspace.GetCanvas().GetPortPosition(port, false).isNull() == true);
            QComboBox* customMode = inoutFields.findChild<QComboBox*>(QStringLiteral("renderGraphExtentMode"));
            REQUIRE(customMode != nullptr);
            customMode->setCurrentText(QStringLiteral("Custom view scale"));
            Q_EMIT customMode->activated(customMode->currentIndex());
            QSpinBox* denominator = inoutFields.findChild<QSpinBox*>(QStringLiteral("renderGraphScaleDenominator"));
            REQUIRE(denominator != nullptr);
            CHECK(denominator->isEnabled() == true);
            denominator->setValue(3);
            Q_EMIT denominator->editingFinished();
            CHECK(workspace.GetDocument().GetRevision() == beforeScale + 2);
            workspace.Undo();
            workspace.Undo();
            mode = inoutFields.findChild<QComboBox*>(QStringLiteral("renderGraphExtentMode"));
            REQUIRE(mode != nullptr);
        }
        const uint64 revision = workspace.GetDocument().GetRevision();
        mode->setCurrentIndex(1);
        Q_EMIT mode->activated(1);
        CHECK(workspace.GetDocument().GetRevision() == revision + 1);
        CHECK(workspace.GetCanvas().GetPortPosition(port, false).isNull() == false);
        CHECK(workspace.GetDocument().GetDraft(GetRootGraph()).contains(source.toUtf8()) == true);
        if (identity == QStringLiteral("rendersize"))
        {
            REQUIRE(workspace.GetCanvas().RequestLink(QStringLiteral("color.texture"), port) == true);
            const uint64 connectedRevision = workspace.GetDocument().GetRevision();
            QComboBox* connectedMode = inoutFields.findChild<QComboBox*>(QStringLiteral("renderGraphExtentMode"));
            REQUIRE(connectedMode != nullptr);
            connectedMode->setCurrentIndex(0);
            Q_EMIT connectedMode->activated(0);
            CHECK(workspace.GetDocument().GetRevision() == connectedRevision);
            QComboBox* preservedMode = inoutFields.findChild<QComboBox*>(QStringLiteral("renderGraphExtentMode"));
            REQUIRE(preservedMode != nullptr);
            CHECK(preservedMode->currentIndex() == 1);
            workspace.Undo();
        }
        workspace.Undo();
        CHECK(workspace.GetCanvas().GetPortPosition(port, false).isNull() == true);
        workspace.Redo();
        CHECK(workspace.GetCanvas().GetPortPosition(port, false).isNull() == false);
        REQUIRE(workspace.Save() == true);
    };
    QWidget* properties = workspace.findChild<QWidget*>(QStringLiteral("renderGraphProperties"));
    REQUIRE(properties != nullptr);
    if (shouldUseCanvas == false)
    {
        exercise(*properties);
    }
    else
    {
        workspace.resize(1200, 800);
        workspace.show();
        properties->hide();
        QCoreApplication::processEvents();
        RenderGraphCanvas& canvas = workspace.GetCanvas();
        canvas.Rebuild();
        QTimer::singleShot(0, &canvas, [&canvas, &exercise, properties]() {
            QMenu* menu = qobject_cast<QMenu*>(QApplication::activePopupWidget());
            REQUIRE(menu != nullptr);
            QAction* edit = menu->findChild<QAction*>(QStringLiteral("renderGraphEditNodeAction"));
            REQUIRE(edit != nullptr);
            QTimer::singleShot(0, &canvas, [&exercise, properties]() {
                QDialog* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget());
                REQUIRE(dialog != nullptr);
                CHECK(properties->isVisible() == false);
                exercise(*dialog);
                dialog->reject();
            });
            menu->close();
            edit->trigger();
        });
        const QPoint point = canvas.mapFromScene(canvas.GetNodePosition(identity) + QPointF(20, 10));
        QContextMenuEvent context(QContextMenuEvent::Mouse, point, canvas.viewport()->mapToGlobal(point));
        QApplication::sendEvent(canvas.viewport(), &context);
    }
    RenderGraphDocument reopened;
    REQUIRE(reopened.Load(package, GetRootGraph()) == RenderGraphDocumentStatus::Ok);
    CHECK(reopened.GetDraft(GetRootGraph()) == workspace.GetDocument().GetDraft(GetRootGraph()));
}

TEST_CASE("RG3b canvas shows a configuration by domain with typed ports", "[editor][render-graph][canvas]")
{
    QTemporaryDir project;
    const QString package = MakePackage(project);
    RenderGraphDocument document;
    REQUIRE(document.Load(package, GetRootGraph()) == RenderGraphDocumentStatus::Ok);
    RenderGraphCanvas canvas(document);
    canvas.ShowConfiguration(GetRootGraph(), GetDefaultConfiguration());
    CHECK(canvas.GetNodeCount() == 6);
    CHECK(canvas.GetEdgeCount() == 6);
    CHECK(canvas.GetNodeDomain(QStringLiteral("scene")) == RenderGraphDomain::SceneView);
    CHECK(canvas.GetNodeDomain(QStringLiteral("camera")) == RenderGraphDomain::SceneView);
    CHECK(canvas.GetNodeDomain(QStringLiteral("color")) == RenderGraphDomain::Resource);
    CHECK(canvas.GetNodeDomain(QStringLiteral("output")) == RenderGraphDomain::Resource);
    CHECK(canvas.GetNodeDomain(QStringLiteral("raster")) == RenderGraphDomain::Subgraph);
    // Subgraph ports come from the referenced configuration's interface.
    CHECK(canvas.GetPortPosition(QStringLiteral("raster.color"), true).isNull() == false);
    CHECK(canvas.GetPortPosition(QStringLiteral("raster.view"), false).isNull() == false);
    CHECK(canvas.GetPortPosition(QStringLiteral("raster.view"), true).isNull() == true);
    // Unplaced nodes are arranged by dependency for display only: no draft edit happened.
    CHECK(canvas.GetNodePosition(QStringLiteral("raster")).x() > canvas.GetNodePosition(QStringLiteral("scene")).x());
    CHECK(canvas.GetNodePosition(QStringLiteral("output")).x() > canvas.GetNodePosition(QStringLiteral("raster")).x());
    CHECK(document.GetRevision() == 0);
    CHECK(document.IsDirty() == false);

    // The library configuration shows its interface as input and output pseudo-nodes.
    canvas.ShowConfiguration(GetLibrary(), QStringLiteral("ColorAndDepth"));
    CHECK(canvas.GetNodeCount() == 1);
    CHECK(canvas.HasNode(QStringLiteral("input")) == true);
    CHECK(canvas.GetNodeDomain(QStringLiteral("input")) == RenderGraphDomain::Interface);
    CHECK(canvas.GetPortPosition(QStringLiteral("input.scene"), true).isNull() == false);
}

TEST_CASE("Graph canvas colours come from the tokens and share the selection amber",
          "[editor][render-graph][canvas][design-tokens]")
{
    QTemporaryDir project;
    const QString package = MakePackage(project);
    RenderGraphDocument document;
    REQUIRE(document.Load(package, GetRootGraph()) == RenderGraphDocumentStatus::Ok);
    RenderGraphCanvas canvas(document);
    canvas.ShowConfiguration(GetRootGraph(), GetDefaultConfiguration());
    const QColor amber = GetCanvasColour(design::ThemeColour::SelectionAmber);
    CHECK(canvas.backgroundBrush().color() == GetCanvasColour(design::ThemeColour::SurfaceViewport));
    CHECK(amber == GetViewportArgb(design::ThemeColour::SelectionAmber));
    const auto countItems = [&canvas](const QColor& pen, const QColor& brush) {
        int32 count = 0;
        for (const QGraphicsItem* item : canvas.scene()->items())
        {
            const QAbstractGraphicsShapeItem* shape = qgraphicsitem_cast<const QGraphicsRectItem*>(item);
            if (shape == nullptr)
            {
                continue;
            }
            const bool isPenMatch = pen.isValid() == false || shape->pen().color() == pen;
            const bool isBrushMatch = brush.isValid() == false || shape->brush().color() == brush;
            count += isPenMatch == true && isBrushMatch == true ? 1 : 0;
        }
        return count;
    };
    const QColor cardFill = GetCanvasColour(design::ThemeColour::SurfaceRaised);
    CHECK(countItems(QColor(), cardFill) >= canvas.GetNodeCount());
    CHECK(countItems(amber, QColor()) == 0);
    canvas.SelectNode(QStringLiteral("scene"));
    CHECK(countItems(amber, QColor()) >= 1);
}

TEST_CASE("Graph framing controls preserve authored state and frame only node bounds",
          "[editor][render-graph][canvas][framing]")
{
    QTemporaryDir project;
    RenderGraphDocument document;
    REQUIRE(document.Load(MakePackage(project), GetRootGraph()) == RenderGraphDocumentStatus::Ok);
    RenderGraphCanvas canvas(document);
    canvas.resize(900, 600);
    canvas.ShowConfiguration(GetRootGraph(), GetDefaultConfiguration());
    canvas.show();
    QCoreApplication::processEvents();
    QAction* fitGraph = canvas.findChild<QAction*>(QStringLiteral("renderGraphFitGraph"));
    QAction* fitSelection = canvas.findChild<QAction*>(QStringLiteral("renderGraphFitSelection"));
    QAction* resetZoom = canvas.findChild<QAction*>(QStringLiteral("renderGraphResetZoom"));
    QLabel* zoom = canvas.findChild<QLabel*>(QStringLiteral("renderGraphZoomLabel"));
    QToolBar* toolbar = canvas.findChild<QToolBar*>(QStringLiteral("renderGraphFramingToolbar"));
    REQUIRE(fitGraph != nullptr);
    REQUIRE(fitSelection != nullptr);
    REQUIRE(resetZoom != nullptr);
    REQUIRE(zoom != nullptr);
    REQUIRE(toolbar != nullptr);
    CHECK(toolbar->geometry().bottom() < canvas.viewport()->geometry().top());
    CHECK(fitGraph->isEnabled() == true);
    CHECK(fitSelection->isEnabled() == false);
    const QTransform beforeEmptyFit = canvas.transform();
    canvas.FitSelection();
    CHECK(canvas.transform() == beforeEmptyFit);
    canvas.SelectNodes({QStringLiteral("raster"), QStringLiteral("color")});
    const QStringList selected = canvas.GetSelectedNodes();
    const QByteArray draft = document.GetDraft(GetRootGraph());
    const QPointF position = canvas.GetNodePosition(QStringLiteral("raster"));
    CHECK(fitSelection->isEnabled() == true);
    // Transient scene annotations must not change either framing operation.
    QGraphicsRectItem* hint = canvas.scene()->addRect(QRectF(-90000, -90000, 20, 20));
    fitGraph->trigger();
    const float64 graphScale = canvas.transform().m11();
    QRectF allBounds;
    QRectF selectedBounds;
    for (QGraphicsItem* item : canvas.scene()->items())
    {
        if (qgraphicsitem_cast<QGraphicsRectItem*>(item) != nullptr && item->data(0).toString().isEmpty() == false &&
            item->parentItem() == nullptr)
        {
            allBounds = allBounds.united(item->sceneBoundingRect());
            if (selected.contains(item->data(0).toString()) == true)
            {
                selectedBounds = selectedBounds.united(item->sceneBoundingRect());
            }
        }
    }
    CHECK(canvas.mapToScene(canvas.viewport()->rect()).boundingRect().contains(allBounds) == true);
    fitSelection->trigger();
    CHECK(canvas.transform().m11() > graphScale);
    CHECK(canvas.mapToScene(canvas.viewport()->rect()).boundingRect().contains(selectedBounds) == true);
    CHECK((canvas.mapToScene(canvas.viewport()->rect().center()) - selectedBounds.center()).manhattanLength() < 2);
    const QPointF centre = canvas.mapToScene(canvas.viewport()->rect().center());
    resetZoom->trigger();
    CHECK(canvas.transform().m11() == 1);
    CHECK(zoom->text() == QStringLiteral("100%"));
    CHECK((canvas.mapToScene(canvas.viewport()->rect().center()) - centre).manhattanLength() < 2);
    delete hint;
    canvas.resize(420, 300);
    QCoreApplication::processEvents();
    CHECK(toolbar->geometry().bottom() < canvas.viewport()->geometry().top());
    canvas.FitGraph();
    CHECK(canvas.mapToScene(canvas.viewport()->rect()).boundingRect().contains(allBounds) == true);
    CHECK(canvas.GetSelectedNodes() == selected);
    CHECK(canvas.GetNodePosition(QStringLiteral("raster")) == position);
    CHECK(document.GetDraft(GetRootGraph()) == draft);
    CHECK(document.GetRevision() == 0);
    CHECK(document.CanUndo() == false);
    canvas.ShowConfiguration({}, {});
    CHECK(fitGraph->isEnabled() == false);
    CHECK(fitSelection->isEnabled() == false);
    const QTransform empty = canvas.transform();
    canvas.FitGraph();
    canvas.FitSelection();
    CHECK(canvas.transform() == empty);
}

TEST_CASE("Graph framing shortcuts stay scoped to the canvas", "[editor][render-graph][canvas][framing]")
{
    QTemporaryDir project;
    RenderGraphDocument document;
    REQUIRE(document.Load(MakePackage(project), GetRootGraph()) == RenderGraphDocumentStatus::Ok);
    QWidget window;
    QVBoxLayout* layout = new QVBoxLayout(&window);
    QLineEdit* text = new QLineEdit(&window);
    RenderGraphCanvas* canvas = new RenderGraphCanvas(document, &window);
    layout->addWidget(text);
    layout->addWidget(canvas);
    window.resize(900, 650);
    canvas->ShowConfiguration(GetRootGraph(), GetDefaultConfiguration());
    window.show();
    window.activateWindow();
    QCoreApplication::processEvents();
    canvas->SelectNode(QStringLiteral("raster"));
    canvas->setFocus();
    QTest::keyClick(canvas, Qt::Key_F);
    const QTransform selection = canvas->transform();
    QTest::keyClick(canvas, Qt::Key_Home);
    CHECK(canvas->transform().m11() < selection.m11());
    QTest::keySequence(canvas, QKeySequence(QStringLiteral("Ctrl+0")));
    CHECK(canvas->transform().m11() == 1);
    const QTransform beforeText = canvas->transform();
    text->setFocus();
    QTest::keyClicks(text, QStringLiteral("f"));
    QTest::keyClick(text, Qt::Key_Home);
    QTest::keySequence(text, QKeySequence(QStringLiteral("Ctrl+0")));
    CHECK(text->text() == QStringLiteral("f"));
    CHECK(text->cursorPosition() == 0);
    CHECK(canvas->transform() == beforeText);
    CHECK(document.GetRevision() == 0);
}

TEST_CASE("Graph pinch zoom keeps its focal point and never edits the draft", "[editor][render-graph][canvas]")
{
    QTemporaryDir project;
    RenderGraphDocument document;
    REQUIRE(document.Load(MakePackage(project), GetRootGraph()) == RenderGraphDocumentStatus::Ok);
    RenderGraphCanvas canvas(document);
    canvas.resize(900, 600);
    canvas.ShowConfiguration(GetRootGraph(), GetDefaultConfiguration());
    canvas.show();
    QCoreApplication::processEvents();
    canvas.resetTransform();
    canvas.centerOn(600, 150);
    canvas.SelectNode(QStringLiteral("raster"));
    const QStringList selected = canvas.GetSelectedNodes();
    const QByteArray original = document.GetDraft(GetRootGraph());
    const QPointF position(170, 220);
    const QPointF before = canvas.viewportTransform().inverted().map(position);
    const QPointF global = canvas.viewport()->mapToGlobal(position.toPoint());
    const QPointingDevice* device = QPointingDevice::primaryPointingDevice();
    QNativeGestureEvent begin(Qt::BeginNativeGesture, device, 2, position, position, global, 0, {});
    QCoreApplication::sendEvent(canvas.viewport(), &begin);
    QNativeGestureEvent outward(Qt::ZoomNativeGesture, device, 2, position, position, global, 0.25, {});
    QCoreApplication::sendEvent(canvas.viewport(), &outward);
    CHECK(outward.isAccepted() == true);
    CHECK(canvas.transform().m11() == 1.25);
    CHECK(canvas.findChild<QLabel*>(QStringLiteral("renderGraphZoomLabel"))->text() == QStringLiteral("125%"));
    const QPointF after = canvas.viewportTransform().inverted().map(position);
    CHECK((after - before).manhattanLength() < 2);
    QNativeGestureEvent inward(Qt::ZoomNativeGesture, device, 2, position, position, global, -0.2, {});
    QCoreApplication::sendEvent(canvas.viewport(), &inward);
    CHECK(canvas.transform().m11() == 1);
    QNativeGestureEvent end(Qt::EndNativeGesture, device, 2, position, position, global, 0, {});
    QCoreApplication::sendEvent(canvas.viewport(), &end);
    CHECK(canvas.GetSelectedNodes() == selected);
    CHECK(document.GetDraft(GetRootGraph()) == original);
    CHECK(document.GetRevision() == 0);
    CHECK(document.CanUndo() == false);
}

TEST_CASE("Graph wheel and Ctrl+scroll zoom smoothly without a pinch", "[editor][render-graph][canvas]")
{
    RenderGraphDocument document;
    RenderGraphCanvas canvas(document);
    const QPointF position(100, 100);
    QWheelEvent wheel(position, position, {}, QPoint(0, 120), Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase, false);
    QCoreApplication::sendEvent(canvas.viewport(), &wheel);
    CHECK(wheel.isAccepted() == true);
    CHECK(canvas.transform().m11() > 1);
    const float64 before = canvas.transform().m11();
    QWheelEvent
        pixels(position, position, QPoint(0, 12), {}, Qt::NoButton, Qt::ControlModifier, Qt::ScrollUpdate, false);
    QCoreApplication::sendEvent(canvas.viewport(), &pixels);
    CHECK(canvas.transform().m11() > before);
    QWheelEvent
        reverse(position, position, QPoint(0, -12), {}, Qt::NoButton, Qt::ControlModifier, Qt::ScrollUpdate, false);
    QCoreApplication::sendEvent(canvas.viewport(), &reverse);
    CHECK(qAbs(canvas.transform().m11() - before) < 0.000001);
    CHECK(document.GetRevision() == 0);
}

TEST_CASE("Graph two-finger touchpad scroll pans without zooming or editing", "[editor][render-graph][canvas]")
{
    QTemporaryDir project;
    RenderGraphDocument document;
    REQUIRE(document.Load(MakePackage(project), GetRootGraph()) == RenderGraphDocumentStatus::Ok);
    RenderGraphCanvas canvas(document);
    canvas.resize(300, 200);
    canvas.ShowConfiguration(GetRootGraph(), GetDefaultConfiguration());
    canvas.show();
    QCoreApplication::processEvents();
    canvas.resetTransform();
    canvas.centerOn(canvas.sceneRect().center());
    canvas.SelectNode(QStringLiteral("raster"));
    const QStringList selected = canvas.GetSelectedNodes();
    const QByteArray original = document.GetDraft(GetRootGraph());
    const QPointF position(120, 90);
    const QPointF before = canvas.viewportTransform().inverted().map(position);
    QWheelEvent begin(position, position, {}, {}, Qt::NoButton, Qt::NoModifier, Qt::ScrollBegin, false);
    QCoreApplication::sendEvent(canvas.viewport(), &begin);
    // Fingers moving right/down drag the content with them, as middle-drag does.
    QWheelEvent scroll(position,
                       position,
                       QPoint(30, 20),
                       QPoint(90, 60),
                       Qt::NoButton,
                       Qt::NoModifier,
                       Qt::ScrollUpdate,
                       false);
    QCoreApplication::sendEvent(canvas.viewport(), &scroll);
    CHECK(scroll.isAccepted() == true);
    CHECK(canvas.transform().m11() == 1);
    const QPointF after = canvas.viewportTransform().inverted().map(position);
    CHECK((before - after - QPointF(30, 20)).manhattanLength() < 2);
    QWheelEvent momentum(position,
                         position,
                         QPoint(-10, 0),
                         QPoint(-30, 0),
                         Qt::NoButton,
                         Qt::NoModifier,
                         Qt::ScrollMomentum,
                         false);
    QCoreApplication::sendEvent(canvas.viewport(), &momentum);
    const QPointF coasted = canvas.viewportTransform().inverted().map(position);
    CHECK((coasted - after - QPointF(10, 0)).manhattanLength() < 2);
    QWheelEvent end(position, position, {}, {}, Qt::NoButton, Qt::NoModifier, Qt::ScrollEnd, false);
    QCoreApplication::sendEvent(canvas.viewport(), &end);
    CHECK(canvas.transform().m11() == 1);
    CHECK(canvas.GetSelectedNodes() == selected);
    CHECK(document.GetDraft(GetRootGraph()) == original);
    CHECK(document.GetRevision() == 0);
    CHECK(document.CanUndo() == false);
}

TEST_CASE("Graph two-finger double-tap frames the whole graph", "[editor][render-graph][canvas]")
{
    QTemporaryDir project;
    RenderGraphDocument document;
    REQUIRE(document.Load(MakePackage(project), GetRootGraph()) == RenderGraphDocumentStatus::Ok);
    RenderGraphCanvas canvas(document);
    canvas.resize(900, 600);
    canvas.ShowConfiguration(GetRootGraph(), GetDefaultConfiguration());
    canvas.show();
    QCoreApplication::processEvents();
    canvas.resetTransform();
    canvas.scale(6, 6);
    const QRectF graph = canvas.scene()->itemsBoundingRect();
    CHECK(canvas.mapToScene(canvas.viewport()->rect()).boundingRect().contains(graph) == false);
    const QPointF position(170, 220);
    const QPointingDevice* device = QPointingDevice::primaryPointingDevice();
    QNativeGestureEvent smartZoom(Qt::SmartZoomNativeGesture, device, 2, position, position, position, 1, {});
    QCoreApplication::sendEvent(canvas.viewport(), &smartZoom);
    CHECK(smartZoom.isAccepted() == true);
    CHECK(canvas.mapToScene(canvas.viewport()->rect()).boundingRect().contains(graph) == true);
    CHECK(document.GetRevision() == 0);
}

TEST_CASE("Graph zoom is bounded and rejects invalid magnification", "[editor][render-graph][canvas]")
{
    RenderGraphDocument document;
    RenderGraphCanvas canvas(document);
    const QPointF position(100, 100);
    const QPointingDevice* device = QPointingDevice::primaryPointingDevice();
    for (int32 index = 0; index < 100; ++index)
    {
        QNativeGestureEvent zoom(Qt::ZoomNativeGesture, device, 2, position, position, position, 1, {});
        QCoreApplication::sendEvent(canvas.viewport(), &zoom);
    }
    const float64 maximum = canvas.transform().m11();
    CHECK(maximum > 1);
    CHECK(maximum < 100);
    for (const float64 value :
         {-1.0, -2.0, std::numeric_limits<float64>::quiet_NaN(), std::numeric_limits<float64>::infinity()})
    {
        QNativeGestureEvent invalid(Qt::ZoomNativeGesture, device, 2, position, position, position, value, {});
        QCoreApplication::sendEvent(canvas.viewport(), &invalid);
        CHECK(canvas.transform().m11() == maximum);
    }
    QNativeGestureEvent rotate(Qt::RotateNativeGesture, device, 2, position, position, position, 30, {});
    QCoreApplication::sendEvent(canvas.viewport(), &rotate);
    CHECK(canvas.transform().m11() == maximum);
    CHECK(canvas.transform().m12() == 0);
    for (int32 index = 0; index < 100; ++index)
    {
        QNativeGestureEvent zoom(Qt::ZoomNativeGesture, device, 2, position, position, position, -0.5, {});
        QCoreApplication::sendEvent(canvas.viewport(), &zoom);
    }
    CHECK(canvas.transform().m11() > 0);
    CHECK(canvas.transform().m11() < 1);
    CHECK(canvas.transform().isInvertible() == true);
    CHECK(document.GetRevision() == 0);
}

TEST_CASE("RG3b canvas drag gestures are one undo step each", "[editor][render-graph][canvas]")
{
    QTemporaryDir project;
    const QString package = MakePackage(project);
    RendererWorkspace workspace({});
    workspace.SetProject(project.path(), 1);
    REQUIRE(workspace.OpenGraph(QDir(package).filePath(GetRootGraph())) == true);
    RenderGraphCanvas& canvas = workspace.GetCanvas();
    REQUIRE(canvas.GetFile() == GetRootGraph());
    REQUIRE(canvas.GetConfiguration() == GetDefaultConfiguration());
    RenderGraphDocument& document = workspace.GetDocument();
    const QPointF scene = canvas.GetNodePosition(QStringLiteral("scene"));
    const QPointF camera = canvas.GetNodePosition(QStringLiteral("camera"));
    const uint64 start = document.GetRevision();
    CAPTURE(scene.x(), scene.y(), camera.x(), camera.y());

    // Many intermediate positions in one gesture produce exactly one committed edit.
    QSignalSpy moves(&canvas, &RenderGraphCanvas::MoveRequested);
    canvas.BeginDrag({QStringLiteral("scene"), QStringLiteral("camera")});
    for (int32 step = 1; step <= 10; ++step)
    {
        canvas.UpdateDrag(QPointF(4.0 * step, 2.5 * step));
        CHECK(document.GetRevision() == start);
    }
    canvas.EndDrag();
    REQUIRE(moves.count() == 1);
    CHECK(document.GetRevision() == start + 1);
    QPoint position;
    REQUIRE(GetLayout(document, QStringLiteral("scene"), position) == true);
    CHECK(position == (scene + QPointF(40, 25)).toPoint());
    REQUIRE(GetLayout(document, QStringLiteral("camera"), position) == true);
    CHECK(position == (camera + QPointF(40, 25)).toPoint());
    CHECK(canvas.GetNodePosition(QStringLiteral("scene")) == scene + QPointF(40, 25));

    // A second gesture of the same node is its own undo step.
    canvas.BeginDrag({QStringLiteral("scene")});
    canvas.UpdateDrag(QPointF(-100, 0));
    canvas.EndDrag();
    CHECK(document.GetRevision() == start + 2);
    workspace.Undo();
    REQUIRE(GetLayout(document, QStringLiteral("scene"), position) == true);
    CHECK(position == (scene + QPointF(40, 25)).toPoint());
    CHECK(canvas.GetNodePosition(QStringLiteral("scene")) == scene + QPointF(40, 25));

    // One undo removes the whole first gesture, restoring display placement for both nodes.
    workspace.Undo();
    CHECK(GetLayout(document, QStringLiteral("scene"), position) == false);
    CHECK(GetLayout(document, QStringLiteral("camera"), position) == false);
    CHECK(canvas.GetNodePosition(QStringLiteral("camera")) == camera);
    CHECK(document.IsDirty() == false);
    workspace.Redo();
    REQUIRE(GetLayout(document, QStringLiteral("camera"), position) == true);
    CHECK(position == (camera + QPointF(40, 25)).toPoint());

    // A gesture that returns to its origin commits nothing.
    const uint64 beforeNoop = document.GetRevision();
    const QPointF outputOriginScene = canvas.GetNodePosition(QStringLiteral("output"));
    canvas.BeginDrag({QStringLiteral("output")});
    canvas.UpdateDrag(QPointF(30, 30));
    canvas.UpdateDrag(QPointF(0, 0));
    canvas.EndDrag();
    const QPointF outputAfterGestureScene = canvas.GetNodePosition(QStringLiteral("output"));
    CAPTURE(outputOriginScene.x(), outputOriginScene.y(), outputAfterGestureScene.x(), outputAfterGestureScene.y());
    CHECK(document.GetRevision() == beforeNoop);
    CHECK(outputAfterGestureScene == outputOriginScene);
}

TEST_CASE("RG3b canvas mouse drag and keyboard removal use document operations", "[editor][render-graph][canvas]")
{
    QTemporaryDir project;
    const QString package = MakePackage(project);
    RendererWorkspace workspace({});
    workspace.resize(1400, 800);
    workspace.SetProject(project.path(), 1);
    REQUIRE(workspace.OpenGraph(QDir(package).filePath(GetRootGraph())) == true);
    workspace.show();
    REQUIRE(QTest::qWaitForWindowExposed(&workspace) == true);
    RenderGraphCanvas& canvas = workspace.GetCanvas();
    RenderGraphDocument& document = workspace.GetDocument();
    canvas.resetTransform();
    const QPointF origin = canvas.GetNodePosition(QStringLiteral("output"));
    canvas.centerOn(origin);
    const QPoint press = ToViewport(canvas, origin + QPointF(20, 10));
    const uint64 start = document.GetRevision();
    QTest::mousePress(canvas.viewport(), Qt::LeftButton, Qt::NoModifier, press);
    CHECK(workspace.GetSelection() == GetRootGraph() + QStringLiteral("#Default/output"));
    for (int32 step = 1; step <= 5; ++step)
    {
        QTest::mouseMove(canvas.viewport(), press + QPoint(6 * step, 4 * step));
    }
    QTest::mouseRelease(canvas.viewport(), Qt::LeftButton, Qt::NoModifier, press + QPoint(30, 20));
    CHECK(document.GetRevision() == start + 1);
    QPoint position;
    REQUIRE(GetLayout(document, QStringLiteral("output"), position) == true);
    CHECK(position == (origin + QPointF(30, 20)).toPoint());

    // Delete removes the selected node and its connections as one undoable edit.
    QTest::keyClick(&canvas, Qt::Key_Delete);
    CHECK(canvas.HasNode(QStringLiteral("output")) == false);
    CHECK(HasEdge(document, QStringLiteral("raster.color"), QStringLiteral("output.texture")) == false);
    workspace.Undo();
    CHECK(canvas.HasNode(QStringLiteral("output")) == true);
    CHECK(HasEdge(document, QStringLiteral("raster.color"), QStringLiteral("output.texture")) == true);
}

TEST_CASE("RG3b canvas rejects illegal links with the validator's reasons", "[editor][render-graph][canvas]")
{
    QTemporaryDir project;
    const QString package = MakePackage(project);
    RendererWorkspace workspace({FindPython(), {}, QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT)});
    workspace.SetProject(project.path(), 3);
    REQUIRE(workspace.OpenGraph(QDir(package).filePath(GetRootGraph())) == true);
    RenderGraphCanvas& canvas = workspace.GetCanvas();
    RenderGraphDocument& document = workspace.GetDocument();
    QSignalSpy rejected(&canvas, &RenderGraphCanvas::LinkRejected);
    // Endpoints and the expected code are distinct named strings.
    // NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
    const auto expectRejected = [&](const QString& from, const QString& to, const QString& code) {
        const uint64 revision = document.GetRevision();
        CHECK(canvas.RequestLink(from, to) == false);
        REQUIRE(rejected.isEmpty() == false);
        CHECK(rejected.takeLast().at(0).toString().startsWith(code + QLatin1Char(':')) == true);
        CHECK(document.GetRevision() == revision);
        CHECK(workspace.GetStatusText().contains(code) == true);
    };
    expectRejected(QStringLiteral("raster.color"), QStringLiteral("camera.target"), QStringLiteral("MultipleWriters"));
    expectRejected(QStringLiteral("output.texture"), QStringLiteral("raster.scene"), QStringLiteral("Port"));
    expectRejected(QStringLiteral("scene.scene"), QStringLiteral("raster.color"), QStringLiteral("MultipleWriters"));
    expectRejected(QStringLiteral("scene.missing"), QStringLiteral("raster.scene"), QStringLiteral("Port"));
    expectRejected(QStringLiteral("scene.scene"), QStringLiteral("camera.view"), QStringLiteral("Port"));

    // Free inputs: type mismatch, then a cycle through the camera that feeds the raster view.
    REQUIRE(document.Disconnect(GetRootGraph(),
                                GetDefaultConfiguration(),
                                QStringLiteral("raster.color"),
                                QStringLiteral("output.texture")) == RenderGraphDocumentStatus::Ok);
    REQUIRE(document.Disconnect(GetRootGraph(),
                                GetDefaultConfiguration(),
                                QStringLiteral("color.texture"),
                                QStringLiteral("camera.target")) == RenderGraphDocumentStatus::Ok);
    canvas.Rebuild();
    expectRejected(QStringLiteral("depth.texture"), QStringLiteral("output.texture"), QStringLiteral("TypeMismatch"));
    expectRejected(QStringLiteral("raster.color"), QStringLiteral("camera.target"), QStringLiteral("Cycle"));

    // A legal link is one undoable Connect through the shared document.
    const uint64 revision = document.GetRevision();
    CHECK(canvas.RequestLink(QStringLiteral("raster.color"), QStringLiteral("output.texture")) == true);
    CHECK(document.GetRevision() == revision + 1);
    CHECK(HasEdge(document, QStringLiteral("raster.color"), QStringLiteral("output.texture")) == true);
    CHECK(canvas.GetEdgeCount() == 5);
    workspace.Undo();
    CHECK(HasEdge(document, QStringLiteral("raster.color"), QStringLiteral("output.texture")) == false);

    // The shared CLI validator reports the same code for an edge the canvas rejects.
    const QString python = FindPython();
    if (python.isEmpty() == true)
    {
        SKIP("python3 is required to run the shared render-graph backend");
    }
    REQUIRE(document.Connect(GetRootGraph(),
                             GetDefaultConfiguration(),
                             QStringLiteral("depth.texture"),
                             QStringLiteral("output.texture")) == RenderGraphDocumentStatus::Ok);
    QSignalSpy finished(&workspace, &RendererWorkspace::JobFinished);
    REQUIRE(workspace.Validate() == true);
    REQUIRE(finished.wait(JOB_TIMEOUT_MILLISECONDS) == true);
    CHECK(workspace.GetLastResult().IsSuccessful == false);
    CHECK(workspace.GetLastResult().Code == QStringLiteral("RenderGraphTypeMismatch"));
}

TEST_CASE("RG3b double-clicking a Subgraph navigates to its source", "[editor][render-graph][canvas]")
{
    QTemporaryDir project;
    const QString package = MakePackage(project);
    RendererWorkspace workspace({});
    workspace.resize(1400, 800);
    workspace.SetProject(project.path(), 1);
    REQUIRE(workspace.OpenGraph(QDir(package).filePath(GetRootGraph())) == true);
    workspace.show();
    REQUIRE(QTest::qWaitForWindowExposed(&workspace) == true);
    RenderGraphCanvas& canvas = workspace.GetCanvas();
    QSignalSpy activated(&canvas, &RenderGraphCanvas::SubgraphActivated);
    CHECK(canvas.ActivateNode(QStringLiteral("missing")) == false);
    canvas.resetTransform();
    const QPointF raster = canvas.GetNodePosition(QStringLiteral("raster"));
    canvas.centerOn(raster);
    tests::DoubleClick(canvas.viewport(), Qt::LeftButton, Qt::NoModifier, ToViewport(canvas, raster + QPointF(30, 8)));
    REQUIRE(activated.count() == 1);
    CHECK(activated.at(0).at(0).toString() == GetLibrary());
    CHECK(canvas.GetFile() == GetLibrary());
    CHECK(canvas.GetConfiguration() == QStringLiteral("ColorAndDepth"));
    CHECK(canvas.HasNode(QStringLiteral("draw")) == true);
    CHECK(workspace.GetSelection() == GetLibrary() + QStringLiteral("#ColorAndDepth"));
    CHECK(workspace.GetSourceFile() == GetLibrary());
    // Navigation is not an edit.
    CHECK(workspace.GetDocument().GetRevision() == 0);
}

TEST_CASE("Canvas supports native Select All toggle additive and Escape selection",
          "[editor][render-graph][canvas][selection]")
{
    QTemporaryDir project;
    const QString package = MakePackage(project);
    RenderGraphDocument document;
    REQUIRE(document.Load(package, GetRootGraph()) == RenderGraphDocumentStatus::Ok);
    RenderGraphCanvas canvas(document);
    canvas.ShowConfiguration(GetRootGraph(), GetDefaultConfiguration());
    canvas.resize(1100, 700);
    canvas.show();
    canvas.activateWindow();
    QCoreApplication::processEvents();
    canvas.setFocus();
    QTest::keySequence(&canvas, QKeySequence(QKeySequence::SelectAll));
    CHECK(canvas.GetSelectedNodes().size() == canvas.GetNodeCount());
    QTest::keyClick(&canvas, Qt::Key_Escape);
    CHECK(canvas.GetSelectedNodes().isEmpty() == true);
    const QPoint scene = ToViewport(canvas, canvas.GetNodePosition(QStringLiteral("scene")) + QPointF(40, 12));
    const QPoint camera = ToViewport(canvas, canvas.GetNodePosition(QStringLiteral("camera")) + QPointF(40, 12));
    QTest::mouseClick(canvas.viewport(), Qt::LeftButton, Qt::NoModifier, scene);
    QTest::mouseClick(canvas.viewport(), Qt::LeftButton, Qt::ControlModifier, camera);
    CHECK(canvas.GetSelectedNodes().size() == 2);
    QTest::mouseClick(canvas.viewport(), Qt::LeftButton, Qt::ControlModifier, scene);
    CHECK(canvas.GetSelectedNodes() == QStringList{QStringLiteral("camera")});
    QTest::mouseClick(canvas.viewport(), Qt::LeftButton, Qt::ShiftModifier, scene);
    CHECK(canvas.GetSelectedNodes().size() == 2);
    CHECK(document.GetRevision() == 0);
}

TEST_CASE("pipeline inspector commits typed ports directly to the undoable draft", "[editor][render-graph][pipeline]")
{
    QTemporaryDir project;
    const QString package = MakePackage(project);
    RendererWorkspace workspace({});
    workspace.SetProject(project.path(), 1);
    REQUIRE(workspace.OpenGraph(QDir(package).filePath(GetRootGraph())) == true);
    QComboBox* kinds = workspace.findChild<QComboBox*>(QStringLiteral("renderGraphNewKind"));
    REQUIRE(kinds != nullptr);
    CHECK(kinds->findText(QStringLiteral("Raster")) < 0);
    kinds->setCurrentText(QStringLiteral("ComputePipeline"));
    QPushButton* add = workspace.findChild<QPushButton*>(QStringLiteral("renderGraphAddNode"));
    REQUIRE(add != nullptr);
    add->click();
    CHECK(workspace.GetSelection().endsWith(QStringLiteral("/computepipeline")) == true);
    RenderGraphPipelineEditor* editor = workspace.findChild<RenderGraphPipelineEditor*>();
    REQUIRE(editor != nullptr);
    QPushButton* addInput = editor->findChild<QPushButton*>(QStringLiteral("renderGraphAdd_inputs"));
    REQUIRE(addInput != nullptr);
    const uint64 revision = workspace.GetDocument().GetRevision();
    addInput->click();
    CHECK(workspace.GetDocument().GetRevision() == revision + 1);
    QTableWidget* inputs = editor->findChild<QTableWidget*>(QStringLiteral("inputs"));
    REQUIRE(inputs != nullptr);
    REQUIRE(inputs->rowCount() == 1);
    inputs->item(0, 0)->setText(QStringLiteral("history"));
    CHECK(editor->findChild<QPushButton*>(QStringLiteral("renderGraphApplyPipeline")) == nullptr);
    CHECK(workspace.GetDocument().GetRevision() == revision + 2);
    CHECK(workspace.GetCanvas().GetPortPosition(QStringLiteral("computepipeline.history"), false).isNull() == false);
    workspace.Undo();
    CHECK(workspace.GetCanvas().GetPortPosition(QStringLiteral("computepipeline.history"), false).isNull() == true);
}

TEST_CASE("shader rows create registered sources through Properties and canvas controls",
          "[editor][render-graph][pipeline][shader-creation]")
{
    QTemporaryDir project;
    const QString package = MakePackage(project);
    RendererWorkspace workspace({});
    workspace.SetProject(project.path(), 1);
    REQUIRE(workspace.OpenGraph(QDir(package).filePath(GetRootGraph())) == true);
    workspace.SetLivePreview(false);
    QComboBox* kinds = workspace.findChild<QComboBox*>(QStringLiteral("renderGraphNewKind"));
    REQUIRE(kinds != nullptr);
    kinds->setCurrentText(QStringLiteral("RayTracingPipeline"));
    QPushButton* add = workspace.findChild<QPushButton*>(QStringLiteral("renderGraphAddNode"));
    REQUIRE(add != nullptr);
    add->click();
    const auto exercise = [&workspace, &package](RenderGraphPipelineEditor* editor) {
        REQUIRE(editor != nullptr);
        QGroupBox* advanced = editor->findChild<QGroupBox*>(QStringLiteral("renderGraphRayAdvanced"));
        QSpinBox* attributes = editor->findChild<QSpinBox*>(QStringLiteral("renderGraphRay_attribute_bytes"));
        QPushButton* automatic = editor->findChild<QPushButton*>(QStringLiteral("renderGraphRayAutomatic"));
        REQUIRE(advanced != nullptr);
        REQUIRE(attributes != nullptr);
        REQUIRE(automatic != nullptr);
        CHECK(advanced->isChecked() == false);
        const uint64 stateRevision = workspace.GetDocument().GetRevision();
        advanced->setChecked(true);
        CHECK(workspace.GetDocument().GetRevision() == stateRevision);
        constexpr int32 TRIANGLE_ATTRIBUTE_BYTES = 8;
        attributes->setValue(TRIANGLE_ATTRIBUTE_BYTES);
        CHECK(workspace.GetDocument().GetRevision() == stateRevision + 1);
        CHECK(workspace.GetDocument().GetDraft(GetRootGraph()).contains("attribute_bytes") == true);
        automatic->click();
        CHECK(workspace.GetDocument().GetRevision() == stateRevision + 2);
        CHECK(workspace.GetDocument().GetDraft(GetRootGraph()).contains("attribute_bytes") == false);
        CHECK(advanced->isChecked() == false);
        QComboBox* launchMode = editor->findChild<QComboBox*>(QStringLiteral("rayLaunchSizeMode"));
        REQUIRE(launchMode != nullptr);
        CHECK(launchMode->currentText() == QStringLiteral("Match color target"));
        const uint64 sizeRevision = workspace.GetDocument().GetRevision();
        launchMode->setCurrentIndex(1);
        CHECK(workspace.GetDocument().GetRevision() == sizeRevision + 1);
        CHECK(workspace.GetDocument().GetDraft(GetRootGraph()).contains("ColorTarget") == false);
        launchMode->setCurrentIndex(0);
        CHECK(workspace.GetDocument().GetRevision() == sizeRevision + 2);
        CHECK(workspace.GetDocument().GetDraft(GetRootGraph()).contains("ColorTarget") == true);
        QPushButton* addShader = editor->findChild<QPushButton*>(QStringLiteral("renderGraphAdd_shaders"));
        REQUIRE(addShader != nullptr);
        QTableWidget* shaders = editor->findChild<QTableWidget*>(QStringLiteral("shaders"));
        REQUIRE(shaders != nullptr);
        QComboBox* language = editor->findChild<QComboBox*>(QStringLiteral("renderGraphNewShaderLanguage"));
        REQUIRE(language != nullptr);
        CHECK(language->currentText() == QStringLiteral("LUSL (.lusl)"));
        addShader->click();
        REQUIRE(workspace.GetSelectedShaderSources().size() == 1);
        const QString originalLusl = workspace.GetSelectedShaderSources().first();
        CHECK(originalLusl.endsWith(QStringLiteral(".lusl")) == true);
        const QByteArray luslBytes = workspace.GetDocument().GetDraft(originalLusl);
        CHECK(shaders->item(0, 2)->text() != QStringLiteral("Program"));
        shaders->setCurrentCell(0, 2);
        QLineEdit* programNameOrNull = editor->findChild<QLineEdit*>(QStringLiteral("renderGraphProgramName"));
        REQUIRE(programNameOrNull != nullptr);
        CHECK(programNameOrNull->isReadOnly() == true);
        CHECK(programNameOrNull->text() == shaders->item(0, 2)->text());
        shaders->item(0, 0)->setText(QStringLiteral("raygen"));
        const QStringList firstSources = workspace.GetSelectedShaderSources();
        REQUIRE(firstSources.size() == 1);
        CHECK(firstSources.first() != originalLusl);
        CHECK(firstSources.first().endsWith(QStringLiteral(".lusl")) == true);
        CHECK(workspace.GetDocument().GetDraft(firstSources.first()) == luslBytes);
        language->setCurrentText(QStringLiteral("Slang (.slang)"));
        addShader->click();
        REQUIRE(workspace.GetSelectedShaderSources().size() == 2);
        const QString originalSlang = workspace.GetSelectedShaderSources().last();
        CHECK(originalSlang.endsWith(QStringLiteral(".slang")) == true);
        const QByteArray slangBytes = workspace.GetDocument().GetDraft(originalSlang);
        shaders->item(1, 0)->setText(QStringLiteral("closestHit"));
        const QString renamedSlang = workspace.GetSelectedShaderSources().last();
        CHECK(renamedSlang != originalSlang);
        CHECK(renamedSlang.endsWith(QStringLiteral(".slang")) == true);
        CHECK(workspace.GetDocument().GetDraft(renamedSlang) == slangBytes);
        QComboBox* stage = qobject_cast<QComboBox*>(shaders->cellWidget(1, 1));
        REQUIRE(stage != nullptr);
        const QStringList beforeStageChange = workspace.GetDocument().GetFiles();
        stage->setCurrentText(QStringLiteral("closest_hit"));
        const QStringList sources = workspace.GetSelectedShaderSources();
        REQUIRE(sources.size() == 2);
        CHECK(sources.first() == firstSources.first());
        QComboBox* selector = workspace.findChild<QComboBox*>(QStringLiteral("renderGraphSourceFile"));
        REQUIRE(selector != nullptr);
        for (const QString& source : sources)
        {
            CHECK(selector->findText(source) >= 0);
            CHECK(workspace.GetDocument().GetDraft(source).contains("ShaderMain") == true);
        }
        CHECK(workspace.GetDocument().GetDraft(sources.last()).contains("SurfaceHit") == true);
        CHECK(workspace.GetDocument().GetFiles() == beforeStageChange);
        stage->setCurrentText(QStringLiteral("miss"));
        CHECK(workspace.GetSelectedShaderSources() == sources);
        CHECK(workspace.GetDocument().GetFiles() == beforeStageChange);
        CHECK(workspace.GetDocument().GetDraft(sources.last()).contains("SceneContext scene, Ray ray,") == true);
        CHECK(editor->findChild<QTableWidget*>(QStringLiteral("shaders")) == shaders);
        stage->setCurrentText(QStringLiteral("closest_hit"));
        workspace.Undo();
        CHECK(workspace.GetDocument().GetDraft(sources.last()).contains("SceneContext scene, Ray ray,") == true);
        workspace.Undo();
        CHECK(workspace.GetDocument().GetDraft(sources.last()).contains("SurfaceHit") == true);
        workspace.Undo();
        CHECK(workspace.GetDocument().GetFiles() == beforeStageChange);
        CHECK(selector->findText(sources.last()) >= 0);
        CHECK(workspace.GetDocument().GetDraft(sources.last()).contains("RayLaunch") == true);
        workspace.Undo();
        CHECK(workspace.GetDocument().GetDraft(originalSlang) == slangBytes);
        CHECK(workspace.GetDocument().GetFiles().contains(renamedSlang) == false);
        workspace.Undo();
        CHECK(workspace.GetSelectedShaderSources() == firstSources);
        workspace.Undo();
        CHECK(workspace.GetDocument().GetDraft(originalLusl) == luslBytes);
        CHECK(workspace.GetDocument().GetFiles().contains(firstSources.first()) == false);
        workspace.Undo();
        CHECK(workspace.GetSelectedShaderSources().isEmpty() == true);
        workspace.Redo();
        workspace.Redo();
        workspace.Redo();
        workspace.Redo();
        workspace.Redo();
        workspace.Redo();
        workspace.Redo();
        CHECK(workspace.GetSelectedShaderSources() == sources);
        CHECK(workspace.GetDocument().GetFiles() == beforeStageChange);
        // Undo/Redo rebuilds the field controls; use the currently displayed editor.
        const auto getCurrentEditor = [&workspace]() -> RenderGraphPipelineEditor* {
            QWidget* ownerOrNull = QApplication::activeModalWidget();
            if (ownerOrNull == nullptr)
            {
                ownerOrNull = &workspace;
            }
            for (RenderGraphPipelineEditor* candidate : ownerOrNull->findChildren<RenderGraphPipelineEditor*>())
            {
                if (candidate->isHidden() == false)
                {
                    return candidate;
                }
            }
            return nullptr;
        };
        REQUIRE(workspace.Save() == true);
        const QDir savedPackage(package);
        for (const QString& source : sources)
        {
            CHECK(ReadFile(savedPackage.filePath(source)) == workspace.GetDocument().GetDraft(source));
        }
        RenderGraphPipelineEditor* currentEditorOrNull = getCurrentEditor();
        REQUIRE(currentEditorOrNull != nullptr);
        QTableWidget* currentTable = currentEditorOrNull->findChild<QTableWidget*>(QStringLiteral("shaders"));
        QPushButton* removeShader =
            currentEditorOrNull->findChild<QPushButton*>(QStringLiteral("renderGraphRemove_shaders"));
        REQUIRE(currentTable != nullptr);
        REQUIRE(removeShader != nullptr);
        // Removing untouched rows reclaims both source files and manifest registrations.
        currentTable->setCurrentCell(1, 0);
        removeShader->click();
        REQUIRE(workspace.GetSelectedShaderSources() == firstSources);
        currentTable->setCurrentCell(0, 0);
        removeShader->click();
        REQUIRE(workspace.GetSelectedShaderSources().isEmpty() == true);
        for (const QString& source : sources)
        {
            CHECK(workspace.GetDocument().GetFiles().contains(source) == false);
            CHECK(QFileInfo::exists(savedPackage.filePath(source)) == true);
        }
        REQUIRE(workspace.Save() == true);
        for (const QString& source : sources)
        {
            CHECK(QFileInfo::exists(savedPackage.filePath(source)) == false);
        }
        workspace.Undo();
        CHECK(workspace.GetSelectedShaderSources() == firstSources);
        workspace.Undo();
        CHECK(workspace.GetSelectedShaderSources() == sources);
        REQUIRE(workspace.Save() == true);
        for (const QString& source : sources)
        {
            CHECK(ReadFile(savedPackage.filePath(source)) == workspace.GetDocument().GetDraft(source));
        }
        CHECK(QFileInfo::exists(savedPackage.filePath(originalLusl)) == false);
        CHECK(QFileInfo::exists(savedPackage.filePath(originalSlang)) == false);
        currentEditorOrNull = getCurrentEditor();
        REQUIRE(currentEditorOrNull != nullptr);
        QPushButton* completeShader =
            currentEditorOrNull->findChild<QPushButton*>(QStringLiteral("renderGraphAdd_shaders"));
        QTableWidget* completeShaders = currentEditorOrNull->findChild<QTableWidget*>(QStringLiteral("shaders"));
        REQUIRE(completeShader != nullptr);
        REQUIRE(completeShaders != nullptr);
        completeShader->click();
        constexpr int32 MISS_ROW = 2;
        completeShaders->item(MISS_ROW, 0)->setText(QStringLiteral("miss"));
        QComboBox* missStage = qobject_cast<QComboBox*>(completeShaders->cellWidget(MISS_ROW, 1));
        REQUIRE(missStage != nullptr);
        const QByteArray beforeTechnique = workspace.GetDocument().GetDraft(QStringLiteral("main.lushader.json"));
        missStage->setCurrentText(QStringLiteral("miss"));
        CHECK(workspace.GetSelectedShaderSources().size() == 3);
        CHECK(workspace.GetDocument()
                  .GetDraft(QStringLiteral("main.lushader.json"))
                  .contains("RendererTriangles.RayTracing") == true);
        workspace.Undo();
        CHECK(workspace.GetDocument().GetDraft(QStringLiteral("main.lushader.json")) == beforeTechnique);
        workspace.Redo();
        CHECK(workspace.GetDocument()
                  .GetDraft(QStringLiteral("main.lushader.json"))
                  .contains("RendererTriangles.RayTracing") == true);
        REQUIRE(workspace.Save() == true);
        for (const QString& source : sources)
        {
            CHECK(QFileInfo::exists(QDir(package).filePath(source)) == true);
        }
        QDialog* dialogOrNull = qobject_cast<QDialog*>(QApplication::activeModalWidget());
        if (dialogOrNull != nullptr)
        {
            const uint64 revision = workspace.GetDocument().GetRevision();
            QTableWidget* currentShadersOrNull = dialogOrNull->findChild<QTableWidget*>(QStringLiteral("shaders"));
            REQUIRE(currentShadersOrNull != nullptr);
            currentShadersOrNull->item(0, 2)->setText(QStringLiteral("Geometry"));
            CHECK(workspace.GetDocument().GetRevision() == revision);
            QLabel* errorOrNull = dialogOrNull->findChild<QLabel*>(QStringLiteral("renderGraphNodeError"));
            REQUIRE(errorOrNull != nullptr);
            CHECK(errorOrNull->isVisible() == true);
            CHECK(errorOrNull->text().contains(QStringLiteral("Geometry")) == true);
            CHECK(errorOrNull->text().contains(QStringLiteral("Set program to Program")) == true);
            currentShadersOrNull = dialogOrNull->findChild<QTableWidget*>(QStringLiteral("shaders"));
            REQUIRE(currentShadersOrNull != nullptr);
            currentShadersOrNull->item(0, 2)->setText(QStringLiteral("Program"));
            CHECK(workspace.GetDocument().GetRevision() == revision + 1);
            CHECK(errorOrNull->isVisible() == false);
            QLineEdit* currentNameOrNull =
                dialogOrNull->findChild<QLineEdit*>(QStringLiteral("renderGraphProgramName"));
            QPushButton* removeOrNull =
                dialogOrNull->findChild<QPushButton*>(QStringLiteral("renderGraphRemove_shaders"));
            REQUIRE(currentNameOrNull != nullptr);
            REQUIRE(removeOrNull != nullptr);
            while (currentShadersOrNull->rowCount() > 0)
            {
                const int32 count = currentShadersOrNull->rowCount();
                currentShadersOrNull->setCurrentCell(count - 1, 0);
                removeOrNull->click();
                REQUIRE(currentShadersOrNull->rowCount() == count - 1);
            }
            CHECK(currentNameOrNull->text().isEmpty() == true);
        }
    };
    SECTION("Properties")
    {
        exercise(workspace.findChild<RenderGraphPipelineEditor*>());
    }
    SECTION("canvas with Properties hidden")
    {
        workspace.resize(1200, 800);
        workspace.show();
        QWidget* properties = workspace.findChild<QWidget*>(QStringLiteral("renderGraphProperties"));
        REQUIRE(properties != nullptr);
        properties->hide();
        QCoreApplication::processEvents();
        RenderGraphCanvas& canvas = workspace.GetCanvas();
        canvas.Rebuild();
        QTimer::singleShot(0, &canvas, [&canvas, &exercise, properties]() {
            QMenu* menu = qobject_cast<QMenu*>(QApplication::activePopupWidget());
            REQUIRE(menu != nullptr);
            QAction* edit = menu->findChild<QAction*>(QStringLiteral("renderGraphEditNodeAction"));
            REQUIRE(edit != nullptr);
            QTimer::singleShot(0, &canvas, [&exercise, properties]() {
                QDialog* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget());
                REQUIRE(dialog != nullptr);
                CHECK(properties->isVisible() == false);
                exercise(dialog->findChild<RenderGraphPipelineEditor*>());
                dialog->reject();
            });
            menu->close();
            edit->trigger();
        });
        const QPoint point =
            canvas.mapFromScene(canvas.GetNodePosition(QStringLiteral("raytracingpipeline")) + QPointF(20, 10));
        QContextMenuEvent context(QContextMenuEvent::Mouse, point, canvas.viewport()->mapToGlobal(point));
        QApplication::sendEvent(canvas.viewport(), &context);
    }
}

TEST_CASE("Draw selection shares one Properties and canvas edit with undo and save",
          "[editor][render-graph][canvas][draw-selection]")
{
    QTemporaryDir project;
    const QString package = MakePackage(project);
    const QDir source(QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT "/tests/sdk_consumer/rg2/transparent"));
    WriteFile(QDir(package).filePath(GetRootGraph()), ReadFile(source.filePath(GetRootGraph())));
    const QString manifestFile = QStringLiteral("main.lushader.json");
    QByteArray manifest = ReadFile(source.filePath(manifestFile + QStringLiteral(".in")));
    manifest.replace("@RG2_TEST_PROFILES@", "[\"metal\", \"wgsl\"]");
    WriteFile(QDir(package).filePath(manifestFile), manifest);
    RendererWorkspace workspace({});
    workspace.SetProject(project.path(), 1);
    REQUIRE(workspace.OpenGraph(QDir(package).filePath(GetRootGraph())) == true);
    workspace.SetLivePreview(false);
    REQUIRE(workspace.SelectNode(GetRootGraph(), GetDefaultConfiguration(), QStringLiteral("panes")) == true);
    QWidget propertiesHost;
    static_cast<void>(workspace.TakeInspectorPanel(&propertiesHost));
    workspace.resize(1200, 800);
    workspace.show();
    QCoreApplication::processEvents();
    const QByteArray original = workspace.GetDocument().GetDraft(GetRootGraph());
    bool hasExercised = false;
    const auto exercise = [&](QWidget& inoutControls) {
        QComboBox* selectionOrNull = inoutControls.findChild<QComboBox*>(QStringLiteral("renderGraphDrawSelection"));
        REQUIRE(selectionOrNull != nullptr);
        CHECK(selectionOrNull->currentData().toString() == QStringLiteral("Transparent"));
        CHECK(selectionOrNull->toolTip().contains(QStringLiteral("flat RendererStatic")) == true);
        CHECK(selectionOrNull->toolTip().contains(QStringLiteral("unlit")) == true);
        selectionOrNull->setCurrentIndex(selectionOrNull->findData(QStringLiteral("Opaque")));
        const QJsonObject edited = FindNode(workspace.GetDocument(), QStringLiteral("panes"));
        const QJsonObject invocation = edited.value(QStringLiteral("invocation")).toObject();
        CHECK(invocation.value(QStringLiteral("order")) == QStringLiteral("State"));
        CHECK(invocation.value(QStringLiteral("coverage")).toArray() == QJsonArray{QStringLiteral("Opaque")});
        CHECK(edited.value(QStringLiteral("state")).toObject().value(QStringLiteral("depth_write")).toBool() == true);
        workspace.Undo();
        CHECK(workspace.GetDocument().GetDraft(GetRootGraph()) == original);
        workspace.Redo();
        CHECK(FindNode(workspace.GetDocument(), QStringLiteral("panes")) == edited);
        hasExercised = true;
    };
    SECTION("Properties")
    {
        exercise(propertiesHost);
    }
    SECTION("canvas with Properties hidden")
    {
        propertiesHost.hide();
        RenderGraphCanvas& canvas = workspace.GetCanvas();
        canvas.Rebuild();
        QTimer::singleShot(0, &canvas, [&canvas, &exercise, &propertiesHost]() {
            QMenu* menuOrNull = qobject_cast<QMenu*>(QApplication::activePopupWidget());
            REQUIRE(menuOrNull != nullptr);
            QAction* editOrNull = menuOrNull->findChild<QAction*>(QStringLiteral("renderGraphEditNodeAction"));
            REQUIRE(editOrNull != nullptr);
            QTimer::singleShot(0, &canvas, [&exercise, &propertiesHost]() {
                QDialog* dialogOrNull = qobject_cast<QDialog*>(QApplication::activeModalWidget());
                REQUIRE(dialogOrNull != nullptr);
                CHECK(propertiesHost.isVisible() == false);
                exercise(*dialogOrNull);
                dialogOrNull->reject();
            });
            menuOrNull->close();
            editOrNull->trigger();
        });
        const QPoint point = canvas.mapFromScene(canvas.GetNodePosition(QStringLiteral("panes")) + QPointF(20, 10));
        QContextMenuEvent context(QContextMenuEvent::Mouse, point, canvas.viewport()->mapToGlobal(point));
        QApplication::sendEvent(canvas.viewport(), &context);
    }
    REQUIRE(hasExercised == true);
    const bool isSaved = workspace.Save();
    INFO(workspace.GetStatusText().toStdString());
    REQUIRE(isSaved == true);
    RenderGraphDocument reloaded;
    REQUIRE(reloaded.Load(package, GetRootGraph()) == RenderGraphDocumentStatus::Ok);
    CHECK(FindNode(reloaded, QStringLiteral("panes")) == FindNode(workspace.GetDocument(), QStringLiteral("panes")));
}

TEST_CASE("scene ray query budgets share Properties and canvas history with Properties hidden",
          "[editor][render-graph][canvas][query-budgets]")
{
    QTemporaryDir project;
    const QDir source(QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT "/tests/sdk_consumer/rg2/scene_ray"));
    const QString package = QDir(project.path()).filePath(QStringLiteral("graphs"));
    for (const QString& file : {GetRootGraph(),
                                QStringLiteral("main_shaders/geometry.slang"),
                                QStringLiteral("main_shaders/color.slang"),
                                QStringLiteral("main_shaders/depth.slang"),
                                QStringLiteral("main_shaders/generate.slang"),
                                QStringLiteral("main_shaders/miss.slang"),
                                QStringLiteral("main_shaders/closest.slang"),
                                QStringLiteral("main_shaders/payload.slang")})
    {
        WriteFile(QDir(package).filePath(file), ReadFile(source.filePath(file)));
    }
    const QString manifestFile = QStringLiteral("main.lushader.json");
    QByteArray manifestBytes = ReadFile(source.filePath(manifestFile + QStringLiteral(".in")));
    manifestBytes.replace("@RG2_TEST_PROFILES@", "[\"metal\", \"wgsl\"]");
    QJsonObject manifest = QJsonDocument::fromJson(manifestBytes).object();
    QJsonArray techniques = manifest.value(QStringLiteral("techniques")).toArray();
    QJsonObject technique = techniques.last().toObject();
    QJsonObject interface = technique.value(QStringLiteral("scene_interface")).toObject();
    interface.insert(QStringLiteral("surface_queries"), 1);
    interface.insert(QStringLiteral("visibility_queries"), 1);
    technique.insert(QStringLiteral("scene_interface"), interface);
    techniques.replace(techniques.size() - 1, technique);
    manifest.insert(QStringLiteral("techniques"), techniques);
    WriteFile(QDir(package).filePath(manifestFile), EncodeCanonicalJson(manifest));
    RendererWorkspace workspace({});
    workspace.SetProject(project.path(), 1);
    REQUIRE(workspace.OpenGraph(QDir(package).filePath(GetRootGraph())) == true);
    workspace.SetLivePreview(false);
    REQUIRE(workspace.SelectNode(GetRootGraph(), GetDefaultConfiguration(), QStringLiteral("trace")) == true);
    QWidget propertiesHost;
    static_cast<void>(workspace.TakeInspectorPanel(&propertiesHost));
    workspace.resize(1200, 800);
    workspace.show();
    QCoreApplication::processEvents();
    const QByteArray originalManifest = workspace.GetDocument().GetDraft(manifestFile);
    const QByteArray originalGraph = workspace.GetDocument().GetDraft(GetRootGraph());
    const uint64 revision = workspace.GetDocument().GetRevision();
    bool hasExercised = false;
    QByteArray editedManifest;
    const auto exercise = [&](QWidget& inoutControls) {
        QSpinBox* surfaceOrNull = inoutControls.findChild<QSpinBox*>(QStringLiteral("renderGraphSurfaceQueries"));
        QSpinBox* visibilityOrNull = inoutControls.findChild<QSpinBox*>(QStringLiteral("renderGraphVisibilityQueries"));
        REQUIRE(surfaceOrNull != nullptr);
        REQUIRE(visibilityOrNull != nullptr);
        CHECK(surfaceOrNull->value() == 1);
        CHECK(visibilityOrNull->value() == 1);
        surfaceOrNull->setValue(2);
        CHECK(workspace.GetDocument().GetRevision() == revision);
        REQUIRE(QMetaObject::invokeMethod(surfaceOrNull, "editingFinished") == true);
        CHECK(workspace.GetDocument().GetRevision() == revision + 1);
        CHECK(inoutControls.findChild<QSpinBox*>(QStringLiteral("renderGraphSurfaceQueries")) == surfaceOrNull);
        REQUIRE(QMetaObject::invokeMethod(surfaceOrNull, "editingFinished") == true);
        CHECK(workspace.GetDocument().GetRevision() == revision + 1);
        visibilityOrNull->setValue(0);
        REQUIRE(QMetaObject::invokeMethod(visibilityOrNull, "editingFinished") == true);
        CHECK(workspace.GetDocument().GetRevision() == revision + 2);
        RenderGraphSceneQueryBudgets edited;
        REQUIRE(workspace.GetDocument().GetSceneQueryBudgets(edited) == true);
        CHECK(edited.SurfaceQueries == 2);
        CHECK(edited.VisibilityQueries == 0);
        CHECK(workspace.GetDocument().GetDraft(GetRootGraph()) == originalGraph);
        CHECK(workspace.GetDocument().GetSaved(manifestFile) == originalManifest);
        editedManifest = workspace.GetDocument().GetDraft(manifestFile);
        workspace.Undo();
        workspace.Undo();
        CHECK(workspace.GetDocument().GetDraft(manifestFile) == originalManifest);
        workspace.Redo();
        workspace.Redo();
        CHECK(workspace.GetDocument().GetDraft(manifestFile) == editedManifest);
        hasExercised = true;
    };
    SECTION("Properties")
    {
        exercise(propertiesHost);
    }
    SECTION("canvas with Properties hidden")
    {
        propertiesHost.hide();
        RenderGraphCanvas& canvas = workspace.GetCanvas();
        canvas.Rebuild();
        QTimer::singleShot(0, &canvas, [&canvas, &exercise, &propertiesHost]() {
            QMenu* menuOrNull = qobject_cast<QMenu*>(QApplication::activePopupWidget());
            REQUIRE(menuOrNull != nullptr);
            QAction* editOrNull = menuOrNull->findChild<QAction*>(QStringLiteral("renderGraphEditNodeAction"));
            REQUIRE(editOrNull != nullptr);
            QTimer::singleShot(0, &canvas, [&exercise, &propertiesHost]() {
                QDialog* dialogOrNull = qobject_cast<QDialog*>(QApplication::activeModalWidget());
                REQUIRE(dialogOrNull != nullptr);
                CHECK(propertiesHost.isVisible() == false);
                exercise(*dialogOrNull);
                dialogOrNull->reject();
            });
            menuOrNull->close();
            editOrNull->trigger();
        });
        const QPoint point = canvas.mapFromScene(canvas.GetNodePosition(QStringLiteral("trace")) + QPointF(20, 10));
        QContextMenuEvent context(QContextMenuEvent::Mouse, point, canvas.viewport()->mapToGlobal(point));
        QApplication::sendEvent(canvas.viewport(), &context);
    }
    REQUIRE(hasExercised == true);
    const bool isSaved = workspace.Save();
    INFO(workspace.GetStatusText().toStdString());
    REQUIRE(isSaved == true);
    CHECK(ReadFile(QDir(package).filePath(manifestFile)) == editedManifest);
    RenderGraphDocument reloaded;
    REQUIRE(reloaded.Load(package, GetRootGraph()) == RenderGraphDocumentStatus::Ok);
    RenderGraphSceneQueryBudgets saved;
    REQUIRE(reloaded.GetSceneQueryBudgets(saved) == true);
    CHECK(saved.SurfaceQueries == 2);
    CHECK(saved.VisibilityQueries == 0);
}

TEST_CASE("legacy ray materials can be enabled from canvas with Properties hidden",
          "[editor][render-graph][canvas][scene-materials]")
{
    QTemporaryDir project;
    const QDir source(QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT "/tests/sdk_consumer/rg2/raytracing"));
    const QString package = QDir(project.path()).filePath(QStringLiteral("graphs"));
    for (const QString& file : {GetRootGraph(),
                                QStringLiteral("main_shaders/geometry.slang"),
                                QStringLiteral("main_shaders/color.slang"),
                                QStringLiteral("main_shaders/depth.slang"),
                                QStringLiteral("main_shaders/generate.slang"),
                                QStringLiteral("main_shaders/miss.slang"),
                                QStringLiteral("main_shaders/closest.slang")})
    {
        WriteFile(QDir(package).filePath(file), ReadFile(source.filePath(file)));
    }
    QByteArray manifest = ReadFile(source.filePath(QStringLiteral("main.lushader.json.in")));
    manifest.replace("@RG2_TEST_PROFILES@", "[\"metal\", \"wgsl\"]");
    QJsonObject fullManifest = QJsonDocument::fromJson(manifest).object();
    const QJsonArray programs = fullManifest.value(QStringLiteral("programs")).toArray();
    QJsonObject budgets = fullManifest.value(QStringLiteral("budgets")).toObject();
    budgets.insert(QStringLiteral("programs"), programs.size());
    budgets.insert(QStringLiteral("artifacts"),
                   programs.size() * fullManifest.value(QStringLiteral("profiles")).toArray().size());
    fullManifest.insert(QStringLiteral("budgets"), budgets);
    manifest = EncodeCanonicalJson(fullManifest);
    const QString manifestFile = QStringLiteral("main.lushader.json");
    WriteFile(QDir(package).filePath(manifestFile), manifest);
    RendererWorkspace workspace({});
    workspace.resize(1400, 800);
    workspace.SetProject(project.path(), 1);
    REQUIRE(workspace.OpenGraph(QDir(package).filePath(GetRootGraph())) == true);
    workspace.show();
    REQUIRE(QTest::qWaitForWindowExposed(&workspace) == true);
    REQUIRE(workspace.SelectNode(GetRootGraph(), GetDefaultConfiguration(), QStringLiteral("trace")) == true);
    QWidget inspectorHost;
    static_cast<void>(workspace.TakeInspectorPanel(&inspectorHost));
    inspectorHost.hide();
    RenderGraphCanvas& canvas = workspace.GetCanvas();
    canvas.resetTransform();
    const QPointF position = canvas.GetNodePosition(QStringLiteral("trace"));
    canvas.centerOn(position);
    // Source text already belongs to the document while the presentation refresh is deferred.
    QComboBox* sourceFileOrNull = workspace.findChild<QComboBox*>(QStringLiteral("renderGraphSourceFile"));
    QPlainTextEdit* sourceOrNull = workspace.findChild<QPlainTextEdit*>(QStringLiteral("renderGraphSource"));
    REQUIRE(sourceFileOrNull != nullptr);
    REQUIRE(sourceOrNull != nullptr);
    const QString editedFile = QStringLiteral("main_shaders/closest.slang");
    sourceFileOrNull->setCurrentText(editedFile);
    const QByteArray originalSource = workspace.GetDocument().GetDraft(editedFile);
    sourceOrNull->appendPlainText(QStringLiteral("// Preserve this accepted source edit."));
    const QByteArray editedSource = workspace.GetDocument().GetDraft(editedFile);
    REQUIRE(editedSource != originalSource);
    REQUIRE(editedSource.contains("// Preserve this accepted source edit.") == true);
    const QStringList shaderSources = workspace.GetSelectedShaderSources();
    const QStringList originalFiles = workspace.GetDocument().GetFiles();
    const uint64 revision = workspace.GetDocument().GetRevision();
    const QByteArray before = workspace.GetDocument().GetDraft(manifestFile);
    bool shouldExpand = false;
    SECTION("explicit material migration") {}
    SECTION("bundle expansion from the canvas")
    {
        shouldExpand = true;
    }
    QTimer::singleShot(0, &workspace, [&workspace, shouldExpand]() {
        QMenu* menuOrNull = workspace.findChild<QMenu*>(QStringLiteral("renderGraphNodeMenu"));
        REQUIRE(menuOrNull != nullptr);
        QAction* enable = menuOrNull->findChild<QAction*>(
            shouldExpand == true ? QStringLiteral("renderGraphExpandSceneBundleAction")
                                 : QStringLiteral("renderGraphEnableSceneMaterialsAction"));
        REQUIRE(enable != nullptr);
        REQUIRE(enable->isEnabled() == true);
        enable->trigger();
        menuOrNull->close();
    });
    const QPoint point = canvas.mapFromScene(position + QPointF(30, 10));
    QContextMenuEvent context(QContextMenuEvent::Mouse, point, canvas.viewport()->mapToGlobal(point));
    QCoreApplication::sendEvent(canvas.viewport(), &context);
    if (shouldExpand == true)
    {
        CHECK(canvas.IsSceneBundleExpanded(QStringLiteral("trace")) == true);
        CHECK(canvas.GetPortPosition(QStringLiteral("trace.scene_geometry"), false).isNull() == false);
        CHECK(canvas.GetPortPosition(QStringLiteral("scene.materials"), true).isNull() == false);
        canvas.SetSceneBundleExpanded(QStringLiteral("trace"), false);
        CHECK(canvas.GetPortPosition(QStringLiteral("trace.scene_geometry"), false).isNull() == false);
        CHECK(workspace.GetDocument().GetDraft(GetRootGraph()).contains("trace.scene_lights") == true);
    }
    CHECK(workspace.GetDocument().GetRevision() == revision + 1);
    CHECK(QJsonDocument::fromJson(workspace.GetDocument().GetDraft(manifestFile))
              .object()
              .value(QStringLiteral("budgets"))
              .toObject() == budgets);
    CHECK(workspace.GetDocument().GetDraft(manifestFile).contains("scene_interface") == true);
    CHECK(workspace.GetSelectedShaderSources().size() == 3);
    CHECK(workspace.GetSelectedShaderSources() == shaderSources);
    CHECK(workspace.GetDocument().GetFiles() == originalFiles);
    for (const QString& file : workspace.GetSelectedShaderSources())
    {
        CHECK(workspace.GetDocument().GetDraft(file) ==
              (file == editedFile ? editedSource : ReadFile(source.filePath(file))));
    }
    workspace.Undo();
    CHECK(workspace.GetDocument().GetDraft(manifestFile) == before);
    CHECK(workspace.GetDocument().GetDraft(editedFile) == editedSource);
    workspace.Redo();
    CHECK(workspace.GetDocument().GetDraft(manifestFile).contains("scene_interface") == true);
    CHECK(workspace.GetDocument().GetDraft(editedFile).contains("// Preserve this accepted source edit.") == true);
}

TEST_CASE("diagnostic navigation rings the exact port without Properties or draft edits",
          "[editor][render-graph][canvas][diagnostics]")
{
    QTemporaryDir project;
    const QString package = MakePackage(project);
    RendererWorkspace workspace({});
    workspace.SetProject(project.path(), 7);
    REQUIRE(workspace.OpenGraph(QDir(package).filePath(GetRootGraph())) == true);
    workspace.findChild<QWidget*>(QStringLiteral("renderGraphProperties"))->hide();
    RenderGraphCanvas& canvas = workspace.GetCanvas();
    RenderGraphDocument& document = workspace.GetDocument();
    const uint64 revision = document.GetRevision();
    const QByteArray bytes = document.GetDraft(GetRootGraph());
    const QJsonObject location{{QStringLiteral("source"), GetRootGraph()},
                               {QStringLiteral("configuration"), GetDefaultConfiguration()},
                               {QStringLiteral("node"), QStringLiteral("raster")},
                               {QStringLiteral("port"), QStringLiteral("depth")},
                               {QStringLiteral("direction"), QStringLiteral("input")}};
    RenderGraphJobResult result;
    result.Request.ProjectEpoch = 7;
    result.Request.InputIdentity = QByteArray("earlier source");
    result.Code = QStringLiteral("RenderGraphUnboundInput");
    result.Message = QStringLiteral("Unconnected depth");
    result.Location = location;
    result.Diagnostics = QJsonArray{QJsonObject{{QStringLiteral("code"), result.Code},
                                                {QStringLiteral("message"), result.Message},
                                                {QStringLiteral("severity"), QStringLiteral("error")},
                                                {QStringLiteral("location"), location},
                                                {QStringLiteral("expected"), QStringLiteral("DepthTexture")},
                                                {QStringLiteral("actual"), QStringLiteral("unconnected")},
                                                {QStringLiteral("repair"), QStringLiteral("Connect a depth target.")}}};
    workspace.AcceptResult(result);
    REQUIRE(workspace.GetDiagnosticCount() == 1);
    REQUIRE(workspace.ActivateDiagnostic(0) == true);
    CHECK(canvas.GetDiagnosticLocation() == location);
    const auto hasRingAt = [&canvas](QPointF position) {
        for (QGraphicsItem* item : canvas.scene()->items())
        {
            const QGraphicsEllipseItem* ringOrNull = qgraphicsitem_cast<QGraphicsEllipseItem*>(item);
            if (ringOrNull != nullptr && ringOrNull->rect().width() > 20 &&
                ringOrNull->mapToScene(ringOrNull->rect().center()) == position)
            {
                return true;
            }
        }
        return false;
    };
    CHECK(hasRingAt(canvas.GetPortPosition(QStringLiteral("raster.depth"), false)) == true);
    workspace.AcceptResult(result);
    CHECK(canvas.GetDiagnosticLocation().isEmpty() == true);
    REQUIRE(workspace.ActivateDiagnostic(0) == true);
    CHECK(canvas.accessibleDescription().contains(QStringLiteral("DepthTexture")) == true);
    CHECK(canvas.accessibleDescription().contains(QStringLiteral("earlier source version")) == true);
    CHECK(workspace.findChild<QWidget*>(QStringLiteral("renderGraphProperties"))->isHidden() == true);
    CHECK(document.GetRevision() == revision);
    CHECK(document.GetDraft(GetRootGraph()) == bytes);
    canvas.Rebuild();
    CHECK(canvas.GetDiagnosticLocation().isEmpty() == true);
    CHECK(canvas.accessibleDescription().isEmpty() == true);
    CHECK(canvas.ShowDiagnostic(QJsonObject{{QStringLiteral("node"), QStringLiteral("deleted")}}, {}) == false);
    canvas.ShowConfiguration(GetLibrary(), QStringLiteral("ColorAndDepth"));
    REQUIRE(canvas.ShowDiagnostic(QJsonObject{{QStringLiteral("port"), QStringLiteral("color")},
                                              {QStringLiteral("direction"), QStringLiteral("output")}},
                                  QStringLiteral("Choose a matching output source.")) == true);
    CHECK(hasRingAt(canvas.GetPortPosition(QStringLiteral("#outputs.color"), false)) == true);
    CHECK(document.GetRevision() == revision);
}

TEST_CASE("field diagnostics open the shared canvas editor at the highlighted control",
          "[editor][render-graph][canvas][diagnostics]")
{
    QTemporaryDir project;
    const QString package = MakePackage(project);
    RendererWorkspace workspace({});
    workspace.SetProject(project.path(), 7);
    REQUIRE(workspace.OpenGraph(QDir(package).filePath(GetRootGraph())) == true);
    workspace.findChild<QWidget*>(QStringLiteral("renderGraphProperties"))->hide();
    QString field = QStringLiteral("depth_load");
    QString file = GetLibrary();
    QString configuration = QStringLiteral("ColorAndDepth");
    QString node = QStringLiteral("draw");
    SECTION("legacy attachment load") {}
    SECTION("ray launch field on a hidden tab")
    {
        field = QStringLiteral("invocation.dimensions");
        node = QStringLiteral("raytracingpipeline");
    }
    SECTION("shader assignments on a hidden tab")
    {
        field = QStringLiteral("shaders");
        node = QStringLiteral("raytracingpipeline");
    }
    if (node == QStringLiteral("raytracingpipeline"))
    {
        QComboBox* kinds = workspace.findChild<QComboBox*>(QStringLiteral("renderGraphNewKind"));
        REQUIRE(kinds != nullptr);
        kinds->setCurrentText(QStringLiteral("RayTracingPipeline"));
        workspace.findChild<QPushButton*>(QStringLiteral("renderGraphAddNode"))->click();
        file = GetRootGraph();
        configuration = GetDefaultConfiguration();
    }
    const uint64 revision = workspace.GetDocument().GetRevision();
    RenderGraphJobResult result;
    result.Request.ProjectEpoch = 7;
    result.Code = QStringLiteral("RenderGraphInitialization");
    result.Message = QStringLiteral("Choose Clear");
    result.Location = QJsonObject{{QStringLiteral("source"), file},
                                  {QStringLiteral("configuration"), configuration},
                                  {QStringLiteral("node"), node},
                                  {QStringLiteral("field"), field}};
    workspace.AcceptResult(result);
    bool hasHighlightedField = false;
    QTimer::singleShot(0, &workspace, [&hasHighlightedField, field]() {
        QDialog* dialogOrNull = qobject_cast<QDialog*>(QApplication::activeModalWidget());
        REQUIRE(dialogOrNull != nullptr);
        for (QWidget* control : dialogOrNull->findChildren<QWidget*>())
        {
            if (control->property("isRenderGraphDiagnosticTarget").toBool() == true)
            {
                hasHighlightedField = true;
                CHECK(control->isVisible() == true);
                CHECK((control->property("renderGraphField").toString() == field ||
                       control->objectName() == QStringLiteral("renderGraphField_") + field));
            }
        }
        dialogOrNull->reject();
    });
    REQUIRE(workspace.ActivateDiagnostic(0) == true);
    CHECK(hasHighlightedField == true);
    CHECK(workspace.findChild<QWidget*>(QStringLiteral("renderGraphProperties"))->isHidden() == true);
    CHECK(workspace.GetDocument().GetRevision() == revision);
}

TEST_CASE("persistent buffer capacity edits share canvas and Properties history", "[editor][render-graph][ray-buffer]")
{
    QTemporaryDir project;
    const QString package = MakePackage(project);
    const QString entryPoint = QStringLiteral("main_shaders/color.slang");
    const QString sharedFile = QStringLiteral("main_shaders/edge_table.slang");
    const QString emptyFile = QStringLiteral("main_shaders/helpers.slang");
    const QString luslInclude = QStringLiteral("main_shaders/helpers.luslh");
    WriteFile(QDir(package).filePath(sharedFile),
              "#pragma once\nstruct EdgeTable { uint4 Header; };\n"
              "// struct CommentedOut { uint4 Ignored; };\nstruct ForwardDeclaration;\n"
              "namespace Library { struct Nested { uint4 Ignored; }; }\n");
    WriteFile(QDir(package).filePath(emptyFile), "#pragma once\n");
    WriteFile(QDir(package).filePath(luslInclude), "#pragma once\nstruct LuslTable { uint32 Count; };\n");
    CodeEditorArea codeArea;
    RendererWorkspace workspace({});
    workspace.SetCodeEditorArea(codeArea);
    workspace.SetProject(project.path(), 1);
    REQUIRE(workspace.OpenGraph(QDir(package).filePath(GetRootGraph())) == true);
    workspace.SetLivePreview(false);
    QComboBox* kinds = workspace.findChild<QComboBox*>(QStringLiteral("renderGraphNewKind"));
    QPushButton* add = workspace.findChild<QPushButton*>(QStringLiteral("renderGraphAddNode"));
    REQUIRE(kinds != nullptr);
    REQUIRE(add != nullptr);
    kinds->setCurrentText(QStringLiteral("Buffer"));
    add->click();
    REQUIRE(workspace.SelectNode(GetRootGraph(), GetDefaultConfiguration(), QStringLiteral("buffer")) == true);
    CHECK(workspace.GetCanvas().GetPortPosition(QStringLiteral("buffer.buffer"), true).isNull() == false);
    const auto startSizing = [&workspace, entryPoint, emptyFile, luslInclude](QWidget& inoutFields) {
        QSpinBox* capacity = inoutFields.findChild<QSpinBox*>(QStringLiteral("renderGraphField_bytes"));
        REQUIRE(capacity != nullptr);
        const uint64 revision = workspace.GetDocument().GetRevision();
        capacity->setValue(98304);
        Q_EMIT capacity->editingFinished();
        CHECK(workspace.GetDocument().GetRevision() == revision + 1);
        CHECK(workspace.GetDocument().GetDraft(GetRootGraph()).contains("98304") == true);
        workspace.Undo();
        CHECK(workspace.GetDocument().GetDraft(GetRootGraph()).contains("98304") == false);
        workspace.Redo();
        CHECK(workspace.GetDocument().GetDraft(GetRootGraph()).contains("98304") == true);
        QPushButton* editOrNull = inoutFields.findChild<QPushButton*>(QStringLiteral("renderGraphEditBufferSizing"));
        REQUIRE(editOrNull != nullptr);
        QTimer::singleShot(0, &inoutFields, [entryPoint, emptyFile, luslInclude]() {
            QDialog* sizingOrNull = qobject_cast<QDialog*>(QApplication::activeModalWidget());
            REQUIRE(sizingOrNull != nullptr);
            QDialogButtonBox* buttonsOrNull = sizingOrNull->findChild<QDialogButtonBox*>();
            REQUIRE(buttonsOrNull != nullptr);
            QPushButton* applyOrNull = buttonsOrNull->button(QDialogButtonBox::Apply);
            REQUIRE(applyOrNull != nullptr);
            CHECK(applyOrNull->isEnabled() == false);
            QComboBox* source = sizingOrNull->findChild<QComboBox*>(QStringLiteral("renderGraphBufferStructSource"));
            QComboBox* types = sizingOrNull->findChild<QComboBox*>(QStringLiteral("renderGraphBufferStructType"));
            QLabel* hint = sizingOrNull->findChild<QLabel*>(QStringLiteral("renderGraphBufferSizingHint"));
            REQUIRE(source != nullptr);
            REQUIRE(types != nullptr);
            REQUIRE(hint != nullptr);
            CHECK(source->findText(entryPoint) >= 0);
            CHECK(source->findText(luslInclude) >= 0);
            QLabel* alignmentNoteOrNull =
                sizingOrNull->findChild<QLabel*>(QStringLiteral("renderGraphBufferLayoutAlignmentNote"));
            REQUIRE(alignmentNoteOrNull != nullptr);
            CHECK(alignmentNoteOrNull->text().contains(QStringLiteral("16-byte buffer word")) == true);
            source->setCurrentText(emptyFile);
            CHECK(hint->text().contains(QStringLiteral("No struct declaration")) == true);
            CHECK(applyOrNull->isEnabled() == false);
            CHECK(hint->text().contains(QStringLiteral("Edit Declaration")) == true);
            QPushButton* editDeclarationOrNull =
                sizingOrNull->findChild<QPushButton*>(QStringLiteral("renderGraphEditBufferDeclaration"));
            REQUIRE(editDeclarationOrNull != nullptr);
            REQUIRE(editDeclarationOrNull->isEnabled() == true);
            QSpinBox* countOrNull = sizingOrNull->findChild<QSpinBox*>(QStringLiteral("renderGraphBufferStructCount"));
            REQUIRE(countOrNull != nullptr);
            countOrNull->setValue(256);
            editDeclarationOrNull->click();
        });
        editOrNull->click();
    };
    bool isLusl = false;
    QWidget* properties = workspace.findChild<QWidget*>(QStringLiteral("renderGraphProperties"));
    REQUIRE(properties != nullptr);
    SECTION("Properties")
    {
        startSizing(*properties);
    }
    SECTION("canvas with Properties hidden")
    {
        isLusl = true;
        workspace.resize(1200, 800);
        workspace.show();
        properties->hide();
        QCoreApplication::processEvents();
        RenderGraphCanvas& canvas = workspace.GetCanvas();
        canvas.Rebuild();
        QTimer::singleShot(0, &canvas, [&canvas, &startSizing, properties]() {
            QMenu* menu = qobject_cast<QMenu*>(QApplication::activePopupWidget());
            REQUIRE(menu != nullptr);
            QAction* edit = menu->findChild<QAction*>(QStringLiteral("renderGraphEditNodeAction"));
            REQUIRE(edit != nullptr);
            QTimer::singleShot(0, &canvas, [&startSizing, properties]() {
                QWidget* details = QApplication::activeModalWidget();
                REQUIRE(details != nullptr);
                CHECK(properties->isVisible() == false);
                startSizing(*details);
            });
            menu->close();
            edit->trigger();
        });
        const QPoint point = canvas.mapFromScene(canvas.GetNodePosition(QStringLiteral("buffer")) + QPointF(20, 10));
        QContextMenuEvent context(QContextMenuEvent::Mouse, point, canvas.viewport()->mapToGlobal(point));
        QApplication::sendEvent(canvas.viewport(), &context);
    }
    QCoreApplication::processEvents();
    CHECK(QApplication::activeModalWidget() == nullptr);
    CodeDocumentTab* declaration = codeArea.GetActiveTabOrNull();
    REQUIRE(declaration != nullptr);
    CHECK(declaration->GetPath() == emptyFile);
    CHECK(declaration->IsPreview() == false);
    CHECK(declaration->GetEditor().toPlainText() == QStringLiteral("#pragma once\n"));
    QPushButton* include = declaration->findChild<QPushButton*>(QStringLiteral("renderGraphInsertSharedIncludeInTab"));
    REQUIRE(include != nullptr);
    QTimer::singleShot(0, declaration, [sharedFile]() {
        QInputDialog* picker = qobject_cast<QInputDialog*>(QApplication::activeModalWidget());
        REQUIRE(picker != nullptr);
        QComboBox* headers = picker->findChild<QComboBox*>();
        REQUIRE(headers != nullptr);
        REQUIRE(headers->findText(sharedFile) >= 0);
        headers->setCurrentText(sharedFile);
        picker->accept();
    });
    include->click();
    CHECK(workspace.GetDocument().GetDraft(emptyFile) ==
          QByteArrayLiteral("#pragma once\n#include \"edge_table.slang\"\n"));
    CHECK(declaration->GetEditor().toPlainText() == QString::fromUtf8(workspace.GetDocument().GetDraft(emptyFile)));

    QTextCursor endCursor = declaration->GetEditor().textCursor();
    endCursor.movePosition(QTextCursor::End);
    declaration->GetEditor().setTextCursor(endCursor);
    QTest::keyClicks(&declaration->GetEditor(), QStringLiteral("struct Repaired { uint4 Words; };"));
    REQUIRE(workspace.GetDocument().GetDraft(emptyFile).contains("struct Repaired") == true);
    CHECK(FindNode(workspace.GetDocument(), QStringLiteral("buffer")).contains(QStringLiteral("shader_struct")) ==
          false);
    QPushButton* returnButton = codeArea.findChild<QPushButton*>(QStringLiteral("codeEditorSessionAction"));
    REQUIRE(returnButton != nullptr);
    CHECK(returnButton->isHidden() == false);
    REQUIRE(workspace.SelectNode(GetRootGraph(), GetDefaultConfiguration(), {}) == true);
    QTimer::singleShot(0, &workspace, [emptyFile, sharedFile, luslInclude, isLusl]() {
        QDialog* sizingOrNull = qobject_cast<QDialog*>(QApplication::activeModalWidget());
        REQUIRE(sizingOrNull != nullptr);
        QComboBox* source = sizingOrNull->findChild<QComboBox*>(QStringLiteral("renderGraphBufferStructSource"));
        QComboBox* types = sizingOrNull->findChild<QComboBox*>(QStringLiteral("renderGraphBufferStructType"));
        QSpinBox* countOrNull = sizingOrNull->findChild<QSpinBox*>(QStringLiteral("renderGraphBufferStructCount"));
        QLabel* hint = sizingOrNull->findChild<QLabel*>(QStringLiteral("renderGraphBufferSizingHint"));
        QDialogButtonBox* buttons = sizingOrNull->findChild<QDialogButtonBox*>();
        REQUIRE(source != nullptr);
        REQUIRE(types != nullptr);
        REQUIRE(countOrNull != nullptr);
        REQUIRE(hint != nullptr);
        REQUIRE(buttons != nullptr);
        QPushButton* applyOrNull = buttons->button(QDialogButtonBox::Apply);
        REQUIRE(applyOrNull != nullptr);
        CHECK(source->currentText() == emptyFile);
        CHECK(types->currentText() == QStringLiteral("Repaired"));
        CHECK(countOrNull->value() == 256);
        CHECK(applyOrNull->isEnabled() == true);
        source->setCurrentText(luslInclude);
        CHECK(types->currentText() == QStringLiteral("LuslTable"));
        CHECK(applyOrNull->isEnabled() == true);
        source->setCurrentText(sharedFile);
        CHECK(types->isEditable() == false);
        CHECK(types->count() == 1);
        CHECK(types->currentText() == QStringLiteral("EdgeTable"));
        CHECK(hint->text().contains(QStringLiteral("No struct declaration")) == false);
        if (isLusl == true)
        {
            source->setCurrentText(luslInclude);
        }
        REQUIRE(applyOrNull->isEnabled() == true);
        applyOrNull->click();
    });
    returnButton->click();
    CHECK(returnButton->isHidden() == true);
    const QString key = QStringLiteral("shader_struct");
    const QString identity = QStringLiteral("buffer");
    const QJsonObject record = FindNode(workspace.GetDocument(), identity).value(key).toObject();
    CHECK(record.value(QStringLiteral("source")).toString() == (isLusl == true ? luslInclude : sharedFile));
    CHECK(record.value(QStringLiteral("type")).toString() ==
          (isLusl == true ? QStringLiteral("LuslTable") : QStringLiteral("EdgeTable")));
    CHECK(record.value(QStringLiteral("count")).toInt() == 256);
    CHECK(FindNode(workspace.GetDocument(), identity).contains(QStringLiteral("bytes")) == false);
    workspace.Undo();
    CHECK(FindNode(workspace.GetDocument(), identity).contains(key) == false);
    workspace.Redo();
    CHECK(FindNode(workspace.GetDocument(), identity).value(key).toObject() == record);
    REQUIRE(workspace.Save() == true);
    RenderGraphDocument reopened;
    REQUIRE(reopened.Load(package, GetRootGraph()) == RenderGraphDocumentStatus::Ok);
    CHECK(reopened.GetDraft(GetRootGraph()) == workspace.GetDocument().GetDraft(GetRootGraph()));
    CHECK(reopened.GetDraft(emptyFile).contains("struct Repaired") == true);
}

TEST_CASE("Buffer sizing previews the rounded storage size before applying", "[editor][render-graph][ray-buffer]")
{
    const QString python = FindPython();
    const QString compiler = QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT "/out/shader-tools/slang/bin/slangc");
    if (python.isEmpty() == true || QFileInfo(compiler).isExecutable() == false)
    {
        SKIP("python3 and the pinned slangc are required");
    }
    QTemporaryDir project;
    const QString package = MakePackage(project);
    const QString declaration = QStringLiteral("main_shaders/table.slang");
    WriteFile(QDir(package).filePath(declaration), "struct Table { uint Count; };\n");
    const QString toolingRoot = QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT);
    RendererWorkspace workspace({python, {}, toolingRoot});
    workspace.SetProject(project.path(), 1);
    workspace.SetBuildTools(toolingRoot, compiler);
    workspace.SetLivePreview(false);
    REQUIRE(workspace.OpenGraph(QDir(package).filePath(GetRootGraph())) == true);
    QComboBox* kindsOrNull = workspace.findChild<QComboBox*>(QStringLiteral("renderGraphNewKind"));
    QPushButton* addOrNull = workspace.findChild<QPushButton*>(QStringLiteral("renderGraphAddNode"));
    REQUIRE(kindsOrNull != nullptr);
    REQUIRE(addOrNull != nullptr);
    kindsOrNull->setCurrentText(QStringLiteral("Buffer"));
    addOrNull->click();
    REQUIRE(workspace.SelectNode(GetRootGraph(), GetDefaultConfiguration(), QStringLiteral("buffer")) == true);
    QWidget* propertiesOrNull = workspace.findChild<QWidget*>(QStringLiteral("renderGraphProperties"));
    REQUIRE(propertiesOrNull != nullptr);
    QPushButton* editOrNull = propertiesOrNull->findChild<QPushButton*>(QStringLiteral("renderGraphEditBufferSizing"));
    REQUIRE(editOrNull != nullptr);
    const uint64 revision = workspace.GetDocument().GetRevision();
    QTimer::singleShot(0, &workspace, [&workspace, declaration, revision]() {
        QDialog* dialogOrNull = qobject_cast<QDialog*>(QApplication::activeModalWidget());
        REQUIRE(dialogOrNull != nullptr);
        QComboBox* sourceOrNull = dialogOrNull->findChild<QComboBox*>(QStringLiteral("renderGraphBufferStructSource"));
        QSpinBox* countOrNull = dialogOrNull->findChild<QSpinBox*>(QStringLiteral("renderGraphBufferStructCount"));
        QLabel* sizeOrNull = dialogOrNull->findChild<QLabel*>(QStringLiteral("renderGraphBufferBytePreview"));
        QDialogButtonBox* buttonsOrNull = dialogOrNull->findChild<QDialogButtonBox*>();
        REQUIRE(sourceOrNull != nullptr);
        REQUIRE(countOrNull != nullptr);
        REQUIRE(sizeOrNull != nullptr);
        REQUIRE(buttonsOrNull != nullptr);
        sourceOrNull->setCurrentText(declaration);
        REQUIRE(QTest::qWaitFor(
                    [sizeOrNull]() {
                        return sizeOrNull->text().contains(QStringLiteral("4 bytes per element · 16 bytes total"));
                    },
                    JOB_TIMEOUT_MILLISECONDS) == true);
        constexpr int32 ELEMENT_CAPACITY = 5;
        countOrNull->setValue(ELEMENT_CAPACITY);
        CHECK(sizeOrNull->text() == QStringLiteral("4 bytes per element · 32 bytes total"));
        CHECK(workspace.GetDocument().GetRevision() == revision);
        buttonsOrNull->button(QDialogButtonBox::Apply)->click();
    });
    editOrNull->click();

    QLabel* summaryOrNull = propertiesOrNull->findChild<QLabel*>(QStringLiteral("renderGraphBufferStructLayout"));
    REQUIRE(summaryOrNull != nullptr);
    CHECK(QTest::qWaitFor(
              [summaryOrNull]() {
                  return summaryOrNull->text().contains(QStringLiteral("4 bytes per element · 32 bytes total"));
              },
              JOB_TIMEOUT_MILLISECONDS) == true);
    CHECK(workspace.GetDocument().GetRevision() == revision + 1);
    CHECK(workspace.IsJobActive() == false);
}

TEST_CASE("Buffer sizing keeps a World Data Buffer's external input", "[editor][render-graph][ray-buffer]")
{
    QTemporaryDir project;
    const QString package = MakePackage(project);
    const QString header = QStringLiteral("main_shaders/records.luslh");
    WriteFile(QDir(package).filePath(header), "#pragma once\nstruct Edge { float32x4 Origin; };\n");
    RendererWorkspace workspace({{}, {}, QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT)});
    workspace.SetProject(project.path(), 1);
    workspace.SetLivePreview(false);
    REQUIRE(workspace.OpenGraph(QDir(package).filePath(GetRootGraph())) == true);
    QComboBox* kindsOrNull = workspace.findChild<QComboBox*>(QStringLiteral("renderGraphNewKind"));
    QPushButton* addOrNull = workspace.findChild<QPushButton*>(QStringLiteral("renderGraphAddNode"));
    REQUIRE(kindsOrNull != nullptr);
    REQUIRE(addOrNull != nullptr);
    kindsOrNull->setCurrentText(QStringLiteral("Buffer"));
    addOrNull->click();
    const QString identity = QStringLiteral("buffer");
    const QString key = QStringLiteral("shader_struct");
    const QJsonObject external{{QStringLiteral("version"), 1}};
    QJsonObject node = FindNode(workspace.GetDocument(), identity);
    node.remove(QStringLiteral("bytes"));
    node.insert(key,
                QJsonObject{{QStringLiteral("source"), header},
                            {QStringLiteral("type"), QStringLiteral("Edge")},
                            {QStringLiteral("count"), 2},
                            {QStringLiteral("world_data"), true},
                            {QStringLiteral("external_input"), external}});
    QString error;
    REQUIRE(workspace.GetDocument().ReplaceNode(GetRootGraph(), GetDefaultConfiguration(), node, &error) ==
            RenderGraphDocumentStatus::Ok);
    REQUIRE(workspace.SelectNode(GetRootGraph(), GetDefaultConfiguration(), identity) == true);
    QWidget* propertiesOrNull = workspace.findChild<QWidget*>(QStringLiteral("renderGraphProperties"));
    REQUIRE(propertiesOrNull != nullptr);
    QPushButton* editOrNull = propertiesOrNull->findChild<QPushButton*>(QStringLiteral("renderGraphEditBufferSizing"));
    REQUIRE(editOrNull != nullptr);
    constexpr int32 RAISED_CAPACITY = 16;
    QTimer::singleShot(0, &workspace, []() {
        QDialog* dialogOrNull = qobject_cast<QDialog*>(QApplication::activeModalWidget());
        REQUIRE(dialogOrNull != nullptr);
        QSpinBox* countOrNull = dialogOrNull->findChild<QSpinBox*>(QStringLiteral("renderGraphBufferStructCount"));
        QDialogButtonBox* buttonsOrNull = dialogOrNull->findChild<QDialogButtonBox*>();
        REQUIRE(countOrNull != nullptr);
        REQUIRE(buttonsOrNull != nullptr);
        countOrNull->setValue(RAISED_CAPACITY);
        buttonsOrNull->button(QDialogButtonBox::Apply)->click();
    });
    editOrNull->click();
    const QJsonObject record = FindNode(workspace.GetDocument(), identity).value(key).toObject();
    CHECK(record.value(QStringLiteral("count")).toInt() == RAISED_CAPACITY);
    CHECK(record.value(QStringLiteral("world_data")).toBool() == true);
    CHECK(record.value(QStringLiteral("external_input")).toObject() == external);
}

TEST_CASE("A detached buffer layout preview stops when its workspace closes", "[editor][render-graph][ray-buffer]")
{
    // Rebuilding Properties detaches the old rows and deletes them later. A preview whose
    // reflection was still debounced must not read the closed workspace's document.
    QPointer<QLabel> detachedOrNull;
    QString detachedText;
    {
        QTemporaryDir project;
        const QString package = MakePackage(project);
        const QString declaration = QStringLiteral("main_shaders/table.slang");
        WriteFile(QDir(package).filePath(declaration), "struct Table { uint Count; };\n");
        RendererWorkspace workspace({});
        workspace.SetProject(project.path(), 1);
        workspace.SetLivePreview(false);
        REQUIRE(workspace.OpenGraph(QDir(package).filePath(GetRootGraph())) == true);
        QComboBox* kindsOrNull = workspace.findChild<QComboBox*>(QStringLiteral("renderGraphNewKind"));
        QPushButton* addOrNull = workspace.findChild<QPushButton*>(QStringLiteral("renderGraphAddNode"));
        REQUIRE(kindsOrNull != nullptr);
        REQUIRE(addOrNull != nullptr);
        kindsOrNull->setCurrentText(QStringLiteral("Buffer"));
        addOrNull->click();
        REQUIRE(workspace.SelectNode(GetRootGraph(), GetDefaultConfiguration(), QStringLiteral("buffer")) == true);
        QWidget* propertiesOrNull = workspace.findChild<QWidget*>(QStringLiteral("renderGraphProperties"));
        REQUIRE(propertiesOrNull != nullptr);
        QPushButton* editOrNull =
            propertiesOrNull->findChild<QPushButton*>(QStringLiteral("renderGraphEditBufferSizing"));
        REQUIRE(editOrNull != nullptr);
        QTimer::singleShot(0, &workspace, [declaration]() {
            QDialog* dialogOrNull = qobject_cast<QDialog*>(QApplication::activeModalWidget());
            REQUIRE(dialogOrNull != nullptr);
            QComboBox* sourceOrNull =
                dialogOrNull->findChild<QComboBox*>(QStringLiteral("renderGraphBufferStructSource"));
            QDialogButtonBox* buttonsOrNull = dialogOrNull->findChild<QDialogButtonBox*>();
            REQUIRE(sourceOrNull != nullptr);
            REQUIRE(buttonsOrNull != nullptr);
            sourceOrNull->setCurrentText(declaration);
            QPushButton* applyOrNull = buttonsOrNull->button(QDialogButtonBox::Apply);
            REQUIRE(applyOrNull != nullptr);
            REQUIRE(applyOrNull->isEnabled() == true);
            applyOrNull->click();
        });
        editOrNull->click();
        detachedOrNull = propertiesOrNull->findChild<QLabel*>(QStringLiteral("renderGraphBufferStructLayout"));
        REQUIRE(detachedOrNull.isNull() == false);
        detachedText = detachedOrNull->text();
        REQUIRE(workspace.SelectNode(GetRootGraph(), GetDefaultConfiguration(), {}) == true);
    }
    // Outlast the reflection debounce without delivering the deferred deletion first.
    constexpr int32 DEBOUNCE_MARGIN_MILLISECONDS = 400;
    QElapsedTimer elapsed;
    elapsed.start();
    while (elapsed.elapsed() < DEBOUNCE_MARGIN_MILLISECONDS)
    {
        QCoreApplication::processEvents(QEventLoop::AllEvents, DEBOUNCE_MARGIN_MILLISECONDS);
    }
    if (detachedOrNull.isNull() == false)
    {
        CHECK(detachedOrNull->text() == detachedText);
    }
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    CHECK(detachedOrNull.isNull() == true);
}

TEST_CASE("Graph Code keeps the package draft and restores the originating canvas node",
          "[editor][render-graph][graph-code]")
{
    QTemporaryDir project;
    const QDir package(MakePackage(project));
    CodeEditorArea code;
    RendererWorkspace workspace({});
    workspace.SetCodeEditorArea(code);
    workspace.SetProject(project.path(), 1);
    REQUIRE(workspace.OpenGraph(package.filePath(GetRootGraph())) == true);
    const QString configuration = QStringLiteral("ColorAndDepth");
    REQUIRE(workspace.SelectNode(GetLibrary(), configuration, QStringLiteral("draw")) == true);
    const QString selection = workspace.GetSelection();
    QSignalSpy opened(&workspace, &RendererWorkspace::ShaderCodeWorkspaceRequested);
    QSignalSpy returned(&workspace, &RendererWorkspace::GraphWorkspaceRequested);
    QPushButton* openSource = workspace.findChild<QPushButton*>(QStringLiteral("renderGraphModeSource"));
    REQUIRE(openSource != nullptr);
    openSource->click();
    REQUIRE(opened.size() == 1);
    const CodeDocumentTab* shader = code.GetActiveTabOrNull();
    REQUIRE(shader != nullptr);
    CHECK(shader->GetPath() == QStringLiteral("main_shaders/geometry.slang"));
    QPushButton* api = code.findChild<QPushButton*>(QStringLiteral("renderGraphShaderApiToggle"));
    QComboBox* files = code.findChild<QComboBox*>(QStringLiteral("renderGraphSourceFile"));
    REQUIRE(api != nullptr);
    REQUIRE(files != nullptr);
    CHECK(api->isEnabled() == true);

    const int32 graphIndex = files->findText(GetLibrary());
    REQUIRE(graphIndex >= 0);
    files->setCurrentIndex(graphIndex);
    Q_EMIT files->activated(graphIndex);
    CodeDocumentTab* json = code.GetActiveTabOrNull();
    REQUIRE(json != nullptr);
    CHECK(json->GetPath() == GetLibrary());
    CHECK(json->IsReadOnly() == false);
    CHECK(api->isEnabled() == false);
    const QByteArray original = workspace.GetDocument().GetDraft(GetLibrary());
    json->GetEditor().moveCursor(QTextCursor::End);
    QTest::keyClicks(&json->GetEditor(), QStringLiteral(" "));
    CHECK(workspace.GetDocument().GetDraft(GetLibrary()) == original + ' ');
    CHECK(ReadFile(package.filePath(GetLibrary())) == original);

    REQUIRE(workspace.SelectNode(GetLibrary(), configuration, {}) == true);
    QPushButton* back = code.findChild<QPushButton*>(QStringLiteral("renderGraphReturnFromCode"));
    REQUIRE(back != nullptr);
    back->click();
    CHECK(returned.size() == 1);
    CHECK(workspace.GetSelection() == selection);
    CHECK(workspace.GetCanvas().GetFile() == GetLibrary());
    CHECK(workspace.Save() == true);
    CHECK(ReadFile(package.filePath(GetLibrary())) == original + ' ');
}

TEST_CASE("Graph Code dropdown opens the selected shared LUSL header", "[editor][render-graph][graph-code]")
{
    QTemporaryDir project;
    const QDir package(MakePackage(project));
    const QString shader = QStringLiteral("main_shaders/color.slang");
    const QString header = QStringLiteral("shared.luslh");
    const QByteArray source = QByteArrayLiteral("#pragma once\nstruct Shared { uint32 Count; };\n");
    WriteFile(package.filePath(header), source);
    CodeEditorArea code;
    RendererWorkspace workspace({});
    workspace.SetCodeEditorArea(code);
    workspace.SetProject(project.path(), 1);
    REQUIRE(workspace.OpenGraph(package.filePath(GetRootGraph())) == true);
    REQUIRE(workspace.OpenGraphSource(shader) == true);
    code.show();

    QComboBox* pickerOrNull = code.findChild<QComboBox*>(QStringLiteral("renderGraphSourceFile"));
    REQUIRE(pickerOrNull != nullptr);
    CHECK(pickerOrNull->currentText() == shader);
    const int32 headerIndex = pickerOrNull->findText(header);
    REQUIRE(headerIndex >= 0);
    pickerOrNull->showPopup();
    QAbstractItemView& popup = *pickerOrNull->view();
    REQUIRE(popup.isVisible() == true);
    const QModelIndex headerRow = popup.model()->index(headerIndex, pickerOrNull->modelColumn());
    popup.setCurrentIndex(headerRow);
    QTest::keyClick(&popup, Qt::Key_Return);

    const CodeDocumentTab* selectedOrNull = code.GetActiveTabOrNull();
    REQUIRE(selectedOrNull != nullptr);
    CHECK(selectedOrNull->GetPath() == header);
    CHECK(selectedOrNull->GetEditor().toPlainText().toUtf8() == source);
    CHECK(selectedOrNull->IsReadOnly() == false);
    CHECK(pickerOrNull->currentText() == header);
}

TEST_CASE("Analysis rows follow each open shader tab and select their range", "[editor][render-graph][diagnostics]")
{
    QTemporaryDir project;
    const QString package = MakePackage(project);
    const QString callerFile = QStringLiteral("main_shaders/color.slang");
    CodeEditorArea codeArea;
    RendererWorkspace workspace({});
    workspace.SetCodeEditorArea(codeArea);
    workspace.SetProject(project.path(), 1);
    REQUIRE(workspace.OpenGraph(QDir(package).filePath(GetRootGraph())) == true);
    QSignalSpy changes(&workspace, &RendererWorkspace::AnalysisDiagnosticsChanged);
    REQUIRE(workspace.OpenGraphSource(callerFile) == true);
    CodeDocumentTab* tabOrNull = codeArea.GetActiveTabOrNull();
    REQUIRE(tabOrNull != nullptr);
    CodeEditor& editor = tabOrNull->GetEditor();
    CHECK(workspace.GetAnalysisEntries().isEmpty() == true);
    editor.SetAnalysisDiagnostics(
        {{ .Start = 0, .End = 4, .Severity = CodeDiagnosticSeverity::Error, .Message = QStringLiteral("first") }},
        QStringLiteral("slangd"));
    CHECK(changes.isEmpty() == false);
    const QList<ErrorListEntry> entries = workspace.GetAnalysisEntries();
    REQUIRE(entries.size() == 1);
    CHECK(entries.first().Producer == ErrorListProducer::Analysis);
    CHECK(entries.first().File == callerFile);
    CHECK(entries.first().Location == QStringLiteral("1:1"));
    CHECK(entries.first().Origin == QStringLiteral("Analysis (slangd)"));
    CHECK(entries.first().Description == QStringLiteral("first"));
    editor.moveCursor(QTextCursor::End);
    REQUIRE(workspace.ActivateAnalysisDiagnostic(callerFile, 0) == true);
    CHECK(editor.textCursor().selectionStart() == 0);
    CHECK(editor.textCursor().selectionEnd() == 4);
    // A replaced marker or a file without a tab reports failure instead of guessing.
    CHECK(workspace.ActivateAnalysisDiagnostic(callerFile, 1) == false);
    CHECK(workspace.ActivateAnalysisDiagnostic(QStringLiteral("main_shaders/missing.slang"), 0) == false);
}

TEST_CASE("A shader workspace edit changes several package files as one undo step",
          "[editor][render-graph][code-navigation]")
{
    QTemporaryDir project;
    const QString package = MakePackage(project);
    const QString callerFile = QStringLiteral("main_shaders/color.slang");
    const QString helperFile = QStringLiteral("main_shaders/helper.slang");
    const QString helperText = QStringLiteral("float Helper() { return 1; }\n");
    WriteFile(QDir(package).filePath(helperFile), helperText.toUtf8());
    CodeEditorArea codeArea;
    RendererWorkspace workspace({});
    workspace.SetCodeEditorArea(codeArea);
    workspace.SetProject(project.path(), 1);
    REQUIRE(workspace.OpenGraph(QDir(package).filePath(GetRootGraph())) == true);
    REQUIRE(workspace.OpenGraphSource(callerFile) == true);
    CodeDocumentTab* callerTab = codeArea.GetActiveTabOrNull();
    REQUIRE(callerTab != nullptr);
    RenderGraphShaderAssistance* assistanceOrNull = callerTab->findChild<RenderGraphShaderAssistance*>();
    REQUIRE(assistanceOrNull != nullptr);
    CodeEditor& caller = callerTab->GetEditor();
    const QString callerText = caller.toPlainText();
    const QByteArray callerDraft = workspace.GetDocument().GetDraft(callerFile);
    QList<CodeWorkspaceFileChange> changes{
        {{}, callerText, {{0, 0, QStringLiteral("// renamed\n")}}},
        {helperFile, helperText, {{6, 12, QStringLiteral("Twice")}}},
    };

    // A change whose text is no longer its file's draft is refused, and nothing changes.
    changes[1].Text = QStringLiteral("float Helper() { return 2; }\n");
    CHECK(assistanceOrNull->ApplyWorkspaceEdit(callerTab->GetController().Capture().Identity,
                                               changes,
                                               0,
                                               "Rename Symbol") == CodeEditStatus::Conflict);
    CHECK(workspace.GetDocument().GetDraft(callerFile) == callerDraft);
    CHECK(workspace.GetDocument().GetDraft(helperFile) == helperText.toUtf8());

    changes[1].Text = helperText;
    QSignalSpy applied(assistanceOrNull, &RenderGraphShaderAssistance::WorkspaceEditApplied);
    REQUIRE(assistanceOrNull->ApplyWorkspaceEdit(callerTab->GetController().Capture().Identity,
                                                 changes,
                                                 0,
                                                 "Rename Symbol") == CodeEditStatus::Ok);
    CHECK(applied.size() == 1);
    CHECK(workspace.GetDocument().GetDraft(helperFile) == "float Twice() { return 1; }\n");
    CHECK(workspace.GetDocument().GetDraft(callerFile) == "// renamed\n" + callerDraft);
    CHECK(caller.toPlainText() == QStringLiteral("// renamed\n") + callerText);
    // The package history holds both files: one Undo reverts them together.
    workspace.Undo();
    CHECK(workspace.GetDocument().GetDraft(helperFile) == helperText.toUtf8());
    CHECK(workspace.GetDocument().GetDraft(callerFile) == callerDraft);
    CHECK(caller.toPlainText() == callerText);
}

TEST_CASE("Shader Find References results open in the References window across tabs",
          "[editor][render-graph][code-navigation]")
{
    QTemporaryDir project;
    const QString package = MakePackage(project);
    const QString callerFile = QStringLiteral("main_shaders/color.slang");
    const QString helperFile = QStringLiteral("main_shaders/helper.slang");
    const QString helperText = QStringLiteral("float Helper() { return 1; }\n");
    WriteFile(QDir(package).filePath(helperFile), helperText.toUtf8());
    CodeEditorArea codeArea;
    RendererWorkspace workspace({});
    workspace.SetCodeEditorArea(codeArea);
    workspace.SetProject(project.path(), 1);
    REQUIRE(workspace.OpenGraph(QDir(package).filePath(GetRootGraph())) == true);
    REQUIRE(workspace.OpenGraphSource(callerFile) == true);
    CodeDocumentTab* callerTab = codeArea.GetActiveTabOrNull();
    REQUIRE(callerTab != nullptr);
    CodeEditor& caller = callerTab->GetEditor();
    const QString callerText = caller.toPlainText();
    REQUIRE(callerText.size() > 4);
    const CodeReferenceResults results
    {
        .Symbol = QStringLiteral("Helper"),
        .Targets = {{QStringLiteral("Current"), {}, callerText, 0, 4, false},
                    {QStringLiteral("Helper"), helperFile, helperText, 6, 12, false}},
        .Message = {},
    };
    // Without a References window the chooser beside the editor keeps them.
    caller.GetNavigation().ShowReferences(results);
    CHECK(caller.GetNavigation().IsChoosing() == true);
    caller.GetNavigation().Dismiss();

    CodeReferencesWindow window;
    workspace.SetReferencesWindow(&window);
    QSignalSpy shown(&window, &CodeReferencesWindow::ResultsShown);
    caller.GetNavigation().ShowReferences(results);
    CHECK(shown.size() == 1);
    CHECK(caller.GetNavigation().IsChoosing() == false);
    REQUIRE(window.GetResultCount() == 2);
    // A row in another file opens its tab; a row in the finding file brings that tab back.
    REQUIRE(window.ActivateResult(1) == true);
    CodeDocumentTab* helperTab = codeArea.GetActiveTabOrNull();
    REQUIRE(helperTab != nullptr);
    CHECK(helperTab != callerTab);
    CHECK(helperTab->GetEditor().textCursor().selectedText() == QStringLiteral("Helper"));
    REQUIRE(window.ActivateResult(0) == true);
    CHECK(codeArea.GetActiveTabOrNull() == callerTab);
    CHECK(caller.textCursor().selectionStart() == 0);
    CHECK(caller.textCursor().selectionEnd() == 4);
    workspace.SetReferencesWindow(nullptr);
}

TEST_CASE("Used By opens the exact graph use of a shader and returns to the source caret",
          "[editor][render-graph][code-navigation][shader-usages]")
{
    QTemporaryDir project;
    const QString package = MakePackage(project);
    const QString geometryFile = QStringLiteral("main_shaders/geometry.slang");
    CodeEditorArea codeArea;
    RendererWorkspace workspace({});
    workspace.SetCodeEditorArea(codeArea);
    workspace.SetProject(project.path(), 1);
    REQUIRE(workspace.OpenGraph(QDir(package).filePath(GetRootGraph())) == true);
    // Without the tool window there is nowhere to list uses.
    CHECK(workspace.ShowShaderUsages(geometryFile) == false);

    RenderGraphShaderUsagesWindow window;
    workspace.SetShaderUsagesWindow(&window);
    REQUIRE(workspace.OpenGraphSource(geometryFile) == true);
    CodeDocumentTab* sourceTab = codeArea.GetActiveTabOrNull();
    REQUIRE(sourceTab != nullptr);
    CodeEditor& source = sourceTab->GetEditor();
    REQUIRE(source.toPlainText().size() > 8);
    QTextCursor caret = source.textCursor();
    caret.setPosition(8);
    source.setTextCursor(caret);

    // The editor action is the command the palette and the tab's Used By button run.
    QAction* usedBy = source.findChild<QAction*>(QStringLiteral("codeEditor.shaderUsedBy"));
    REQUIRE(usedBy != nullptr);
    CHECK(source.actions().contains(usedBy) == true);
    QSignalSpy shown(&window, &RenderGraphShaderUsagesWindow::ResultsShown);
    usedBy->trigger();
    CHECK(shown.size() == 1);
    // Both Raster configurations of the library compile Geometry from this file.
    REQUIRE(window.GetResultCount() == 2);
    CHECK(window.GetSummary() == QStringLiteral("2 uses of main_shaders/geometry.slang through 1 program"));
    const RenderGraphShaderUse& depthOnly = window.GetUsages().Uses.at(1);
    CHECK(depthOnly.Kind == RenderGraphShaderUseKind::RasterTechnique);
    CHECK(depthOnly.Graph == GetLibrary());
    CHECK(depthOnly.Configuration == QStringLiteral("DepthOnly"));
    CHECK(depthOnly.Node == QStringLiteral("draw"));
    CHECK(depthOnly.Program == QStringLiteral("Geometry"));
    CHECK(depthOnly.Function == QStringLiteral("VSMain"));

    REQUIRE(window.ActivateResult(1) == true);
    CHECK(workspace.GetSelection() == QStringLiteral("rasterize.lurender.json#DepthOnly/draw"));
    REQUIRE(window.ReturnToSource() == true);
    CHECK(codeArea.GetActiveTabOrNull() == sourceTab);
    CHECK(source.textCursor().position() == 8);

    // The DepthOnly node now draws masked geometry, through a technique this package lacks:
    // the old row refuses to open, and Find Again lists only the remaining use.
    RenderGraphDocument& document = workspace.GetDocument();
    QByteArray library = document.GetDraft(GetLibrary());
    const qsizetype depthOnlyStart = library.indexOf("\"DepthOnly\"");
    REQUIRE(depthOnlyStart > 0);
    const QByteArray opaque = QByteArrayLiteral("DefaultOpaque");
    const qsizetype material = library.indexOf(opaque, depthOnlyStart);
    REQUIRE(material > depthOnlyStart);
    library.replace(material, opaque.size(), QByteArrayLiteral("DefaultMasked"));
    REQUIRE(document.SetText(GetLibrary(), library) == RenderGraphDocumentStatus::Ok);
    const QString selection = workspace.GetSelection();
    CHECK(window.ActivateResult(1) == false);
    CHECK(window.GetStatus().startsWith(QStringLiteral("This use changed after Used By ran")) == true);
    CHECK(workspace.GetSelection() == selection);
    REQUIRE(window.FindAgain() == true);
    CHECK(window.GetResultCount() == 1);
    CHECK(window.GetUsages().Uses.first().Configuration == QStringLiteral("ColorAndDepth"));
    workspace.SetShaderUsagesWindow(nullptr);
}

TEST_CASE("A graph tab completes, checks and opens its package references", "[editor][render-graph][references]")
{
    QTemporaryDir project;
    const QString package = MakePackage(project);
    CodeEditorArea codeArea;
    RendererWorkspace workspace({});
    workspace.SetCodeEditorArea(codeArea);
    workspace.SetProject(project.path(), 1);
    REQUIRE(workspace.OpenGraph(QDir(package).filePath(GetRootGraph())) == true);
    REQUIRE(workspace.OpenGraphSource(GetRootGraph()) == true);
    CodeDocumentTab* graphTab = codeArea.GetActiveTabOrNull();
    REQUIRE(graphTab != nullptr);
    CHECK(graphTab->findChild<QObject*>(QStringLiteral("renderGraphPackageReferences")) != nullptr);
    CodeEditor& graph = graphTab->GetEditor();
    // Every reference of the fixture names an existing graph or configuration.
    CHECK(graph.GetAnalysisDiagnosticCount() == 0);

    // Ctrl+click on the Subgraph asset opens the library graph.
    const QString assetValue = QStringLiteral("\"") + GetLibrary() + QStringLiteral("\"");
    const int32 asset = static_cast<int32>(graph.toPlainText().indexOf(assetValue)) + 1;
    REQUIRE(asset > 0);
    Q_EMIT graph.ReferenceActivated(asset + 2);
    CodeDocumentTab* libraryTab = codeArea.GetActiveTabOrNull();
    REQUIRE(libraryTab != nullptr);
    CHECK(libraryTab != graphTab);
    CHECK(libraryTab->GetEditor().toPlainText().contains(QStringLiteral("\"DepthOnly\"")) == true);

    // A missing graph is underlined with its repair; Ctrl+Space lists the package's graphs.
    REQUIRE(workspace.OpenGraphSource(GetRootGraph()) == true);
    REQUIRE(codeArea.GetActiveTabOrNull() == graphTab);
    codeArea.resize(800, 400);
    codeArea.show();
    codeArea.activateWindow();
    graph.setFocus();
    REQUIRE(QTest::qWaitFor([&graph]() { return graph.hasFocus() == true; }));
    QTextCursor value = graph.textCursor();
    value.setPosition(asset);
    value.setPosition(asset + static_cast<int32>(GetLibrary().size()), QTextCursor::KeepAnchor);
    graph.setTextCursor(value);
    QTest::keyClicks(&graph, QStringLiteral("ras"));
    REQUIRE(QTest::qWaitFor([&graph]() { return graph.GetAnalysisDiagnosticCount() == 1; }));
    CHECK(graph.GetAnalysisDiagnostic(0).Message ==
          QStringLiteral("\"ras\" is not a render graph. Choose a .lurender.json with Ctrl+Space."));
    // Qt maps the Ctrl key to Meta on macOS.
#if defined(Q_OS_MACOS)
    constexpr Qt::KeyboardModifier COMPLETE_MODIFIER = Qt::MetaModifier;
#else
    constexpr Qt::KeyboardModifier COMPLETE_MODIFIER = Qt::ControlModifier;
#endif
    QTest::keyClick(&graph, Qt::Key_Space, COMPLETE_MODIFIER);
    QListWidget* popupOrNull = graph.findChild<QListWidget*>(QStringLiteral("codeCompletionList"));
    REQUIRE(popupOrNull != nullptr);
    REQUIRE(popupOrNull->isVisible() == true);
    REQUIRE(popupOrNull->count() == 1);
    CHECK(popupOrNull->item(0)->text() == GetLibrary());
    QTest::keyClick(&graph, Qt::Key_Tab);
    CHECK(graph.toPlainText().contains(assetValue) == true);
    CHECK(graph.GetAnalysisDiagnosticCount() == 0);
}

TEST_CASE("The Render Preview's Shader sources open a program at its entry function",
          "[editor][render-graph][code-navigation][preview-sources]")
{
    QTemporaryDir project;
    const QString package = MakePackage(project);
    const QString geometryFile = QStringLiteral("main_shaders/geometry.slang");
    CodeEditorArea codeArea;
    RendererWorkspace workspace({});
    workspace.SetCodeEditorArea(codeArea);
    workspace.SetProject(project.path(), 1);
    REQUIRE(workspace.OpenGraph(QDir(package).filePath(GetRootGraph())) == true);

    // The Render Preview panel holds the list; without a presented frame it offers Build & Preview.
    QWidget* panel = workspace.TakePreviewPanel(&workspace);
    REQUIRE(panel != nullptr);
    RenderGraphPreviewSources* sources = panel->findChild<RenderGraphPreviewSources*>();
    REQUIRE(sources == &workspace.GetPreviewSources());
    sources->Refresh();
    CHECK(sources->GetState() == RenderGraphPreviewSourcesState::NoPreview);

    // Opening a program's source lands on its entry function's declaration and edits nothing.
    RenderGraphDocument& document = workspace.GetDocument();
    const int32 line = FindRenderGraphEntryFunctionLine(document.GetDraft(geometryFile), QStringLiteral("VSMain"));
    REQUIRE(line > 0);
    bool hasEntryLine = false;
    REQUIRE(workspace.OpenShaderEntry(geometryFile, QStringLiteral("VSMain"), hasEntryLine) == true);
    CHECK(hasEntryLine == true);
    CodeDocumentTab* tab = codeArea.GetActiveTabOrNull();
    REQUIRE(tab != nullptr);
    CHECK(tab->GetEditor().textCursor().blockNumber() + 1 == line);
    CHECK(document.IsDirty() == false);
    // A function the source does not declare opens its first line and says so.
    REQUIRE(workspace.OpenShaderEntry(geometryFile, QStringLiteral("Absent"), hasEntryLine) == true);
    CHECK(hasEntryLine == false);
    CHECK(tab->GetEditor().textCursor().blockNumber() == 0);
    // Only package shaders open.
    CHECK(workspace.OpenShaderEntry(QStringLiteral("absent.slang"), QStringLiteral("VSMain"), hasEntryLine) == false);
}

TEST_CASE("Target Code links generated lines and shader source both ways and goes stale on edits",
          "[editor][render-graph][code-navigation][target-code]")
{
    constexpr int32 TARGET_WAIT_MILLISECONDS = 15000;
    // Longer than the fake tool's slow compile, so a cancelled result has had time to arrive.
    constexpr int32 SLOW_COMPILE_SETTLE_MILLISECONDS = 2500;
    QTemporaryDir project;
    QTemporaryDir tooling;
    const QString package = MakePackage(project);
    const QString geometryFile = QStringLiteral("main_shaders/geometry.slang");
    const QString colorFile = QStringLiteral("main_shaders/color.slang");
    // A LUSL program: its target code maps to the LUSL lines through the lowered module.
    const QString luslFile = QStringLiteral("main_shaders/edges.lusl");
    const QString luslHeader = QStringLiteral("main_shaders/shared.luslh");
    WriteFile(QDir(package).filePath(luslHeader),
              QByteArrayLiteral("float32 Lift(in float32 value)\n"
                                "{ return value * 0.5; }\n"));
    WriteFile(QDir(package).filePath(luslFile),
              QByteArrayLiteral("#include \"scene_shader.luslh\"\n"
                                "#include \"shared.luslh\"\n"
                                "float32x3 ShaderMain(in SceneContext scene, in RayLaunch launch)\n"
                                "{ return float32x3(0); }\n"));
    const QString manifestFile = QDir(package).filePath(QStringLiteral("main.lushader.json"));
    QJsonObject descriptor = QJsonDocument::fromJson(ReadFile(manifestFile)).object();
    QJsonArray programs = descriptor.value(QStringLiteral("programs")).toArray();
    programs.append(QJsonObject{
        {QStringLiteral("id"), QStringLiteral("Edges")},
        {QStringLiteral("stage"), QStringLiteral("compute")},
        {QStringLiteral("input"), QStringLiteral("RayLaunch")},
        {QStringLiteral("output"), QStringLiteral("Radiance")},
        {QStringLiteral("function"), QStringLiteral("ShaderMain")},
        {QStringLiteral("source"), luslFile},
        {QStringLiteral("graph_resources"), false},
    });
    descriptor.insert(QStringLiteral("programs"), programs);
    WriteFile(manifestFile, QJsonDocument(descriptor).toJson());
    // A stand-in for `ludus render-graph shader-target`: generated lines 1, 2 and 5 come from the
    // edited source, line 3 from color.slang, line 4 from the generated wrapper; line 0 has no source.
    WriteFile(QDir(tooling.path()).filePath(QStringLiteral("scripts/python/ludus_tools/render_graph.py")), {});
    WriteFile(QDir(tooling.path()).filePath(QStringLiteral("scripts/python/ludus_tools/__main__.py")),
              QByteArrayLiteral(R"PY(
import base64
import json
import sys
import time
arguments = sys.argv[1:]
def option(name, default=''):
    return arguments[arguments.index(name) + 1] if name in arguments else default
if arguments[arguments.index('render-graph') + 1] != 'shader-target':
    print(json.dumps({'schema': 1, 'error': {'code': 'Unsupported', 'message': 'only shader-target'}}))
    sys.exit(1)
source = option('--source')
draft = base64.b64decode(json.load(sys.stdin)['files'][source]).decode()
is_header = source.endswith('.luslh')
default_context = 'Color' if is_header else 'Geometry'
context = option('--context', default_context)
target = option('--target', 'missing')
if target == 'glsl' and (option('--validator'), option('--spirv-cross')) != ('validator', 'translator'):
    sys.exit('missing GLSL tool overrides')
if target == 'dxil' and (not option('--project') or not option('--tooling-root') or option('--compiler') != 'compiler'):
    sys.exit('missing project DXC selection or compiler override')
if 'broken' in draft:
    print(json.dumps({'schema': 1, 'error': {'code': 'CompileFailed', 'message': 'bad shader'}}))
    sys.exit(1)
if 'slow' in draft and target == 'metal':
    time.sleep(2)
text = '\n'.join(['// ' + context + ' ' + target, 'source 1', 'source 2', 'color 1', 'wrapper', 'source 1 again'])
include = 'main_shaders/shared.luslh' if source.endswith('.lusl') else 'main_shaders/color.slang'
payload = {'schema': 1, 'version': 1, 'contexts': [{'id': context, 'stage': 'vertex', 'programs': []}],
           'context': context, 'stage': 'vertex', 'target': target, 'entry': 'VSMain', 'text': text,
           'files': [{'file': source, 'label': source}, {'file': include, 'label': include},
                     {'file': '', 'label': 'generated wrapper'}],
           'lines': [None, [0, 1], [0, 2], [1, 1], [2, 4], [0, 1]]}
if is_header:
    payload['contexts'] = [{'id': identity, 'stage': 'fragment', 'programs': []}
                           for identity in ('Color', 'Depth')]
if source.endswith(('.lusl', '.luslh')) and target == 'metal':
    payload['line_mapping_note'] = 'Build artifact with shader debug off. Optimization can combine or omit source statements.'
    for label in ('edges.lusl.slang', 'graph_schemas.luslh', 'buffer_layout.luslh', 'scene_shader.luslh'):
        payload['text'] += '\n' + label
        payload['lines'].append([len(payload['files']), 1])
        payload['files'].append({'file': '', 'label': label})
print(json.dumps(payload))
)PY"));
    CodeEditorArea codeArea;
    RendererWorkspace workspace({FindPython(), {}, tooling.path()});
    workspace.SetCodeEditorArea(codeArea);
    workspace.SetProject(project.path(), 1);
    REQUIRE(workspace.OpenGraph(QDir(package).filePath(GetRootGraph())) == true);
    RenderGraphBuildSettings settings;
    settings.ShouldOverrideTools = true;
    settings.Tools.Helper = QStringLiteral("helper");
    settings.Tools.Compiler = QStringLiteral("compiler");
    settings.Tools.Validator = QStringLiteral("validator");
    settings.Tools.SpirvCross = QStringLiteral("translator");
    workspace.SetBuildSettings(settings);
    // Without the tool window there is nowhere to show target code.
    CHECK(workspace.ShowShaderTargetCode(geometryFile) == false);

    RenderGraphShaderTargetWindow window;
    workspace.SetShaderTargetWindow(&window);
    REQUIRE(workspace.OpenGraphSource(geometryFile) == true);
    CodeDocumentTab* sourceTab = codeArea.GetActiveTabOrNull();
    REQUIRE(sourceTab != nullptr);
    CodeEditor& source = sourceTab->GetEditor();
    RenderGraphShaderAssistance* assistance = sourceTab->findChild<RenderGraphShaderAssistance*>();
    REQUIRE(assistance != nullptr);
    const auto waitForCompile = [assistance]() {
        return QTest::qWaitFor([assistance]() { return assistance->IsTargetCodePending() == false; },
                               TARGET_WAIT_MILLISECONDS);
    };
    const auto moveCaret = [](CodeEditor& inoutEditor, int32 line) {
        inoutEditor.setTextCursor(QTextCursor(inoutEditor.document()->findBlockByNumber(line)));
    };

    // The editor action is the command the palette and the tab's Target Code button run.
    QAction* targetCode = source.findChild<QAction*>(QStringLiteral("codeEditor.shaderTargetCode"));
    REQUIRE(targetCode != nullptr);
    CHECK(source.actions().contains(targetCode) == true);
    QSignalSpy shown(&window, &RenderGraphShaderTargetWindow::Shown);
    targetCode->trigger();
    CHECK(shown.size() == 1);
    REQUIRE(waitForCompile() == true);
    REQUIRE(assistance->IsTargetCodeCurrent() == true);
    CodeEditor& generated = window.GetCodeView();
    CHECK(generated.isReadOnly() == true);
    CHECK(generated.toPlainText().startsWith(QStringLiteral("// Geometry")) == true);
    CHECK(window.GetSummary().contains(QStringLiteral("context Geometry")) == true);
    CHECK(window.GetSummary().contains(QStringLiteral("Metal")) == true);
    // The summary names the draft revision the code was compiled from.
    const uint64 compiledRevision = assistance->GetTargetCode().Revision;
    CHECK(window.GetSummary().contains(QStringLiteral("draft r%1 ·").arg(compiledRevision)) == true);
    CHECK(window.GetTarget() == QStringLiteral("metal"));
    CHECK(generated.toPlainText().startsWith(QStringLiteral("// Geometry metal")) == true);
    CHECK(window.GetStatus().isEmpty() == true);

    // Source to generated: the caret's line marks every generated line it produced.
    moveCaret(source, 0);
    CHECK(window.GetLinkedLines() == QList<int32>{1, 5});
    moveCaret(source, 1);
    CHECK(window.GetLinkedLines() == QList<int32>{2});
    CHECK(generated.textCursor().blockNumber() == 2);
    // Generated to source: moving the caret follows it in the same file, without switching tabs.
    moveCaret(generated, 5);
    CHECK(source.textCursor().blockNumber() == 0);
    CHECK(generated.textCursor().blockNumber() == 5);
    moveCaret(generated, 3);
    CHECK(source.textCursor().blockNumber() == 0);
    CHECK(codeArea.GetActiveTabOrNull() == sourceTab);

    // Activation opens a line's source, also in another package file; the wrapper and unmapped
    // lines explain why they open nothing.
    CHECK(window.ActivateGeneratedLine(4) == false);
    CHECK(window.GetStatus().contains(QStringLiteral("generated wrapper")) == true);
    CHECK(window.ActivateGeneratedLine(0) == false);
    CHECK(window.GetStatus().contains(QStringLiteral("no source line")) == true);
    REQUIRE(window.ActivateGeneratedLine(3) == true);
    CodeDocumentTab* colorTab = codeArea.GetActiveTabOrNull();
    REQUIRE(colorTab != nullptr);
    CHECK(colorTab != sourceTab);
    CHECK(colorTab->GetSessionKey().endsWith(colorFile) == true);
    CHECK(colorTab->GetEditor().textCursor().blockNumber() == 0);
    REQUIRE(window.ActivateGeneratedLine(2) == true);
    CHECK(codeArea.GetActiveTabOrNull() == sourceTab);
    CHECK(source.textCursor().blockNumber() == 1);
    CHECK(window.GetStatus().isEmpty() == true);

    // An edit makes the mapping unavailable until Refresh compiles the new draft.
    QTextCursor end(source.document());
    end.movePosition(QTextCursor::End);
    end.insertText(QStringLiteral("\n// edited"));
    CHECK(assistance->IsTargetCodeCurrent() == false);
    QCoreApplication::processEvents();
    // The retained code still names its own revision, and the message names both.
    CHECK(window.GetSummary().contains(QStringLiteral("draft r%1 ·").arg(compiledRevision)) == true);
    CHECK(window.GetStatus().contains(
              QStringLiteral("compiled from draft r%1 and the draft is now r").arg(compiledRevision)) == true);
    CHECK(window.GetLinkedLines().isEmpty() == true);
    CHECK(window.ActivateGeneratedLine(1) == false);
    REQUIRE(window.Refresh() == true);
    REQUIRE(waitForCompile() == true);
    CHECK(assistance->IsTargetCodeCurrent() == true);
    CHECK(assistance->GetTargetCode().Revision > compiledRevision);
    CHECK(window.GetSummary().contains(QStringLiteral("draft r%1 ·").arg(assistance->GetTargetCode().Revision)) ==
          true);
    CHECK(window.GetStatus().isEmpty() == true);

    // A failed compile keeps the last code, names the failure and leaves the mapping off.
    end.insertText(QStringLiteral(" broken"));
    REQUIRE(window.Refresh() == true);
    REQUIRE(waitForCompile() == true);
    CHECK(window.GetStatus().contains(QStringLiteral("bad shader")) == true);
    CHECK(generated.toPlainText().startsWith(QStringLiteral("// Geometry")) == true);
    CHECK(window.GetLinkedLines().isEmpty() == true);

    // Choosing another context while a compile runs drops that compile: its late result for
    // the previous context is never shown.
    QTextCursor whole(source.document());
    whole.select(QTextCursor::Document);
    whole.insertText(QStringLiteral("slow line\nsecond"));
    REQUIRE(window.Refresh() == true);
    CHECK(assistance->IsTargetCodePending() == true);
    assistance->SelectContext(QStringLiteral("Other"));
    CHECK(assistance->IsTargetCodePending() == false);
    QTest::qWait(SLOW_COMPILE_SETTLE_MILLISECONDS);
    CHECK(generated.toPlainText().startsWith(QStringLiteral("// Geometry")) == true);
    CHECK(assistance->IsTargetCodeCurrent() == false);
    REQUIRE(window.Refresh() == true);
    // Refresh again while that compile runs: it waits for the cancelled one to exit, then runs.
    REQUIRE(window.Refresh() == true);
    CHECK(assistance->IsTargetCodePending() == true);
    REQUIRE(waitForCompile() == true);
    CHECK(generated.toPlainText().startsWith(QStringLiteral("// Other")) == true);
    CHECK(assistance->IsTargetCodeCurrent() == true);
    CHECK(window.GetSummary().contains(QStringLiteral("context Other")) == true);

    // The Target list compiles the same context to another target; until that result arrives,
    // the Metal code is not current for the chosen target, so it links nothing.
    CHECK(window.SelectTarget(QStringLiteral("unknown")) == false);
    CHECK(window.GetTarget() == QStringLiteral("metal"));
    QComboBox* targets = window.findChild<QComboBox*>(QStringLiteral("shaderTargetChoice"));
    REQUIRE(targets != nullptr);
    REQUIRE(targets->count() == 5);
    CHECK(targets->itemText(2) == QStringLiteral("SPIR-V assembly"));
    REQUIRE(window.SelectTarget(QStringLiteral("wgsl")) == true);
    CHECK(window.GetTarget() == QStringLiteral("wgsl"));
    CHECK(assistance->IsTargetCodeCurrent() == false);
    CHECK(window.GetSummary().contains(QStringLiteral("WGSL")) == true);
    REQUIRE(waitForCompile() == true);
    CHECK(assistance->IsTargetCodeCurrent() == true);
    CHECK(generated.toPlainText().startsWith(QStringLiteral("// Other wgsl")) == true);
    CHECK(window.GetSummary().contains(QStringLiteral("WGSL")) == true);
    moveCaret(source, 0);
    CHECK(window.GetLinkedLines() == QList<int32>{1, 5});

    for (const QString& target : {QStringLiteral("glsl"), QStringLiteral("dxil")})
    {
        const int32 index = targets->findData(target);
        REQUIRE(index >= 0);
        targets->setCurrentIndex(index);
        REQUIRE(waitForCompile() == true);
        REQUIRE(assistance->IsTargetCodeCurrent() == true);
        CHECK(generated.toPlainText().startsWith(QStringLiteral("// Other ") + target) == true);
        CHECK(window.GetSummary().contains(targets->currentText()) == true);
        moveCaret(source, 1);
        CHECK(window.GetLinkedLines() == QList<int32>{2});
        moveCaret(generated, 5);
        CHECK(source.textCursor().blockNumber() == 0);
        REQUIRE(window.ActivateGeneratedLine(2) == true);
        CHECK(source.textCursor().blockNumber() == 1);
    }

    // A LUSL source offers Target Code too, and its lines link back to the LUSL source.
    REQUIRE(workspace.OpenGraphSource(luslFile) == true);
    CodeDocumentTab* luslTab = codeArea.GetActiveTabOrNull();
    REQUIRE(luslTab != nullptr);
    REQUIRE(luslTab != sourceTab);
    QPushButton* luslTargetButton = luslTab->findChild<QPushButton*>(QStringLiteral("renderGraphShaderTargetCode"));
    REQUIRE(luslTargetButton != nullptr);
    CHECK(luslTargetButton->isEnabled() == true);
    RenderGraphShaderAssistance* luslAssistance = luslTab->findChild<RenderGraphShaderAssistance*>();
    REQUIRE(luslAssistance != nullptr);
    luslTargetButton->click();
    REQUIRE(QTest::qWaitFor([luslAssistance]() { return luslAssistance->IsTargetCodePending() == false; },
                            TARGET_WAIT_MILLISECONDS));
    CHECK(luslAssistance->IsTargetCodeCurrent() == true);
    CHECK(window.GetStatus().isEmpty() == true);
    REQUIRE(window.SelectTarget(QStringLiteral("metal")) == true);
    REQUIRE(QTest::qWaitFor([luslAssistance]() { return luslAssistance->IsTargetCodePending() == false; },
                            TARGET_WAIT_MILLISECONDS));
    REQUIRE(luslAssistance->IsTargetCodeCurrent() == true);
    CHECK(window.GetSummary().contains(QStringLiteral("shader debug off")) == true);
    moveCaret(luslTab->GetEditor(), 1);
    CHECK(window.GetLinkedLines() == QList<int32>{2});
    REQUIRE(window.ActivateGeneratedLine(5) == true);
    CHECK(codeArea.GetActiveTabOrNull() == luslTab);
    CHECK(luslTab->GetEditor().textCursor().blockNumber() == 0);
    for (const QString& label : {QStringLiteral("edges.lusl.slang"),
                                 QStringLiteral("graph_schemas.luslh"),
                                 QStringLiteral("buffer_layout.luslh"),
                                 QStringLiteral("scene_shader.luslh")})
    {
        const QTextBlock block = generated.document()->find(label).block();
        REQUIRE(block.isValid() == true);
        CHECK(window.ActivateGeneratedLine(block.blockNumber()) == false);
        CHECK(window.GetStatus().contains(label) == true);
        CHECK(codeArea.GetActiveTabOrNull() == luslTab);
    }
    moveCaret(generated, 3);
    QTest::keyClick(&generated, Qt::Key_Return);
    CodeDocumentTab* headerTab = codeArea.GetActiveTabOrNull();
    REQUIRE(headerTab != nullptr);
    CHECK(headerTab->GetSessionKey().endsWith(luslHeader) == true);
    CHECK(headerTab->GetEditor().textCursor().blockNumber() == 0);
    CHECK(window.GetStatus().isEmpty() == true);

    // A header's Target Code result populates the same context picker shown in the source tab.
    REQUIRE(workspace.ShowShaderTargetCode(luslHeader) == true);
    RenderGraphShaderAssistance* headerAssistance = headerTab->findChild<RenderGraphShaderAssistance*>();
    REQUIRE(headerAssistance != nullptr);
    const auto waitForHeader = [headerAssistance]() {
        return QTest::qWaitFor([headerAssistance]() { return headerAssistance->IsTargetCodePending() == false; },
                               TARGET_WAIT_MILLISECONDS);
    };
    REQUIRE(waitForHeader() == true);
    CHECK(window.GetSummary().contains(QStringLiteral("context Color")) == true);
    QComboBox* contexts = headerAssistance->findChild<QComboBox*>(QStringLiteral("shaderProgramContext"));
    REQUIRE(contexts != nullptr);
    REQUIRE(contexts->count() == 2);
    const int32 depthIndex = contexts->findData(QStringLiteral("Depth"));
    REQUIRE(depthIndex >= 0);
    Q_EMIT contexts->activated(depthIndex);
    CHECK(headerAssistance->IsTargetCodeCurrent() == false);
    CHECK(window.GetLinkedLines().isEmpty() == true);
    REQUIRE(window.Refresh() == true);
    REQUIRE(waitForHeader() == true);
    CHECK(headerAssistance->IsTargetCodeCurrent() == true);
    CHECK(generated.toPlainText().startsWith(QStringLiteral("// Depth metal")) == true);
    CHECK(window.GetSummary().contains(QStringLiteral("context Depth")) == true);

    codeArea.CloseSessionTab(*headerTab);
    codeArea.CloseSessionTab(*luslTab);
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);

    // The window outlives the shader tab and says so.
    codeArea.CloseSessionTab(*sourceTab);
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    CHECK(window.Refresh() == false);
    CHECK(window.GetStatus().contains(QStringLiteral("has closed")) == true);
    workspace.SetShaderTargetWindow(nullptr);
}

TEST_CASE("Shader definition tabs preserve navigation across authored and generated source",
          "[editor][render-graph][code-navigation]")
{
    QTemporaryDir project;
    const QString package = MakePackage(project);
    const QString callerFile = QStringLiteral("main_shaders/color.slang");
    const QString helperFile = QStringLiteral("main_shaders/helper.slang");
    const QString helperText = QStringLiteral("float Helper() { return 1; }\n");
    WriteFile(QDir(package).filePath(helperFile), helperText.toUtf8());
    CodeEditorArea codeArea;
    RendererWorkspace workspace({});
    workspace.SetCodeEditorArea(codeArea);
    workspace.SetProject(project.path(), 1);
    REQUIRE(workspace.OpenGraph(QDir(package).filePath(GetRootGraph())) == true);
    REQUIRE(workspace.OpenGraphSource(callerFile) == true);
    CodeDocumentTab* callerTab = codeArea.GetActiveTabOrNull();
    REQUIRE(callerTab != nullptr);
    CodeEditor* source = &callerTab->GetEditor();
    QTextCursor caller = source->textCursor();
    caller.setPosition(8);
    source->setTextCursor(caller);
    REQUIRE(source->GetNavigation().Navigate({{}, helperFile, helperText, 6, 12, false}) == true);
    CodeDocumentTab* helper = codeArea.GetActiveTabOrNull();
    REQUIRE(helper != nullptr);
    CHECK(helper->IsPreview() == true);
    CHECK(helper->GetEditor().textCursor().selectedText() == QStringLiteral("Helper"));

    const CodeNavigationTarget generated =
        {QStringLiteral("Scene — shader context, line 1"), {}, QStringLiteral("struct Scene {};"), 7, 12, true};
    REQUIRE(helper->GetEditor().GetNavigation().Navigate(generated) == true);
    CHECK(QApplication::activeModalWidget() == nullptr);
    CodeDocumentTab* preview = codeArea.GetActiveTabOrNull();
    REQUIRE(preview != nullptr);
    CHECK(codeArea.GetTabCount() == 2);
    CHECK(preview->IsPreview() == true);
    CHECK(preview->IsReadOnly() == true);
    CHECK(codeArea.CanSaveActiveTab() == false);
    CHECK(preview->GetEditor().GetLanguage() == CodeLanguage::Slang);
    CHECK(preview->GetEditor().textCursor().selectedText() == QStringLiteral("Scene"));
    const QPushButton* api = codeArea.findChild<QPushButton*>(QStringLiteral("renderGraphShaderApiToggle"));
    REQUIRE(api != nullptr);
    CHECK(api->isEnabled() == true);
    CHECK(codeArea.SaveState().value(QStringLiteral("tabs")).toArray().isEmpty() == true);

    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    preview->GetEditor().GetNavigation().Back();
    CodeDocumentTab* reopened = codeArea.GetActiveTabOrNull();
    REQUIRE(reopened != nullptr);
    CHECK(reopened->GetPath() == helperFile);
    CHECK(reopened->GetEditor().textCursor().position() == 12);
    reopened->GetEditor().GetNavigation().Back();
    CHECK(codeArea.GetActiveTabOrNull() == callerTab);
    CHECK(source->textCursor().position() == 8);
    source->GetNavigation().Forward();
    CHECK(codeArea.GetActiveTabOrNull() == reopened);
    CHECK(reopened->GetEditor().textCursor().position() == 12);
    CHECK(workspace.GetDocument().IsDirty() == false);
}

TEST_CASE("Buffer sizing creates and assigns a declaration in place", "[editor][render-graph][ray-buffer]")
{
    QTemporaryDir project;
    const QString package = MakePackage(project);
    RendererWorkspace workspace({});
    workspace.SetProject(project.path(), 1);
    REQUIRE(workspace.OpenGraph(QDir(package).filePath(GetRootGraph())) == true);
    workspace.SetLivePreview(false);
    workspace.findChild<QComboBox*>(QStringLiteral("renderGraphNewKind"))->setCurrentText(QStringLiteral("Buffer"));
    workspace.findChild<QPushButton*>(QStringLiteral("renderGraphAddNode"))->click();
    REQUIRE(workspace.SelectNode(GetRootGraph(), GetDefaultConfiguration(), QStringLiteral("buffer")) == true);

    const QString file = QStringLiteral("main_shaders/edge_table.luslh");
    const QString manifestFile = QStringLiteral("main.lushader.json");
    const QByteArray manifest = workspace.GetDocument().GetDraft(manifestFile);
    const QByteArray source = QByteArrayLiteral("#pragma once\n\nstruct EdgeTable { uint32 Count; };\n");
    const uint64 revision = workspace.GetDocument().GetRevision();
    QPushButton* edit = workspace.findChild<QPushButton*>(QStringLiteral("renderGraphEditBufferSizing"));
    REQUIRE(edit != nullptr);
    QTabWidget* viewsOrNull = workspace.findChild<QTabWidget*>(QStringLiteral("renderGraphViews"));
    REQUIRE(viewsOrNull != nullptr);
    QWidget* previousViewOrNull = viewsOrNull->currentWidget();
    const QString previouslyOpenSource = workspace.GetSourceFile();
    QTimer::singleShot(0, &workspace, [&workspace, revision, file, source]() {
        QDialog* sizing = qobject_cast<QDialog*>(QApplication::activeModalWidget());
        REQUIRE(sizing != nullptr);
        QPushButton* create = sizing->findChild<QPushButton*>(QStringLiteral("renderGraphNewSharedShader"));
        REQUIRE(create != nullptr);
        QTimer::singleShot(0, sizing, [&workspace, revision, file, source]() {
            QDialog* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget());
            REQUIRE(dialog != nullptr);
            QLineEdit* path = dialog->findChild<QLineEdit*>(QStringLiteral("renderGraphSharedShaderPath"));
            QLabel* problem = dialog->findChild<QLabel*>(QStringLiteral("renderGraphSharedShaderError"));
            QPushButton* submit = dialog->findChild<QPushButton*>(QStringLiteral("renderGraphCreateSharedShader"));
            QComboBox* language = dialog->findChild<QComboBox*>(QStringLiteral("renderGraphSharedShaderLanguage"));
            QLabel* hint = dialog->findChild<QLabel*>(QStringLiteral("renderGraphSharedShaderHint"));
            QPlainTextEdit* editorOrNull =
                dialog->findChild<QPlainTextEdit*>(QStringLiteral("renderGraphBufferDeclarationEditor"));
            REQUIRE(language != nullptr);
            REQUIRE(hint != nullptr);
            CHECK(language->isEnabled() == true);
            CHECK(language->count() == 2);
            CHECK(language->currentText() == QStringLiteral("LUSL include (.luslh)"));
            CHECK(hint->text().contains(QStringLiteral("Define the buffer struct below")) == true);
            REQUIRE(path != nullptr);
            REQUIRE(problem != nullptr);
            REQUIRE(submit != nullptr);
            REQUIRE(editorOrNull != nullptr);
            CHECK(path->text().endsWith(QStringLiteral("shared.luslh")) == true);
            submit->click();
            CHECK(problem->text().contains(QStringLiteral("top-level struct")) == true);
            editorOrNull->setPlainText(QString::fromUtf8(source));
            CHECK(problem->text().isEmpty() == true);
            language->setCurrentText(QStringLiteral("Slang include (.slang)"));
            path->setText(QStringLiteral("main_shaders/color.slang"));
            submit->click();
            CHECK(problem->text().contains(QStringLiteral("already exists")) == true);
            CHECK(problem->text().contains(QStringLiteral("Buffer sizing")) == true);
            CHECK(workspace.GetDocument().GetRevision() == revision);
            language->setCurrentText(QStringLiteral("LUSL include (.luslh)"));
            path->setText(file);
            CHECK(editorOrNull->toPlainText().toUtf8() == source);
            submit->click();
        });
        create->click();
        CHECK(QApplication::activeModalWidget() == sizing);
        QComboBox* filesOrNull = sizing->findChild<QComboBox*>(QStringLiteral("renderGraphBufferStructSource"));
        QComboBox* typesOrNull = sizing->findChild<QComboBox*>(QStringLiteral("renderGraphBufferStructType"));
        QDialogButtonBox* buttonsOrNull = sizing->findChild<QDialogButtonBox*>();
        REQUIRE(filesOrNull != nullptr);
        REQUIRE(typesOrNull != nullptr);
        REQUIRE(buttonsOrNull != nullptr);
        CHECK(filesOrNull->currentText() == file);
        CHECK(typesOrNull->currentText() == QStringLiteral("EdgeTable"));
        CHECK(workspace.GetDocument().GetDraft(file) == source);
        QPushButton* applyOrNull = buttonsOrNull->button(QDialogButtonBox::Apply);
        REQUIRE(applyOrNull != nullptr);
        REQUIRE(applyOrNull->isEnabled() == true);
        applyOrNull->click();
    });
    edit->click();
    CHECK(viewsOrNull->currentWidget() == previousViewOrNull);
    CHECK(workspace.GetSourceFile() == previouslyOpenSource);
    CHECK(workspace.GetDocument().GetRevision() == revision + 2);
    CHECK(workspace.GetDocument().GetDraft(manifestFile) == manifest);
    CHECK(QFileInfo::exists(QDir(package).filePath(file)) == false);
    const QString identity = QStringLiteral("buffer");
    const QString key = QStringLiteral("shader_struct");
    const QJsonObject record = FindNode(workspace.GetDocument(), identity).value(key).toObject();
    CHECK(record.value(QStringLiteral("source")).toString() == file);
    CHECK(record.value(QStringLiteral("type")).toString() == QStringLiteral("EdgeTable"));
    workspace.Undo();
    CHECK(FindNode(workspace.GetDocument(), identity).contains(key) == false);
    CHECK(workspace.GetDocument().GetDraft(file) == source);
    workspace.Undo();
    CHECK(workspace.GetDocument().GetFiles().contains(file) == false);
    workspace.Redo();
    workspace.Redo();
    REQUIRE(workspace.Save() == true);
    CHECK(ReadFile(QDir(package).filePath(file)) == source);
    RenderGraphDocument reopened;
    REQUIRE(reopened.Load(package, GetRootGraph()) == RenderGraphDocumentStatus::Ok);
    CHECK(FindNode(reopened, identity).value(key).toObject() == record);
}

TEST_CASE("Source creates a shared LUSL include using the language picker", "[editor][render-graph][shader-creation]")
{
    QTemporaryDir project;
    const QString package = MakePackage(project);
    RendererWorkspace workspace({});
    workspace.SetProject(project.path(), 1);
    REQUIRE(workspace.OpenGraph(QDir(package).filePath(GetRootGraph())) == true);
    workspace.SetLivePreview(false);
    REQUIRE(workspace.ShowSourceView() == true);
    QComboBox* sources = workspace.findChild<QComboBox*>(QStringLiteral("renderGraphSourceFile"));
    REQUIRE(sources != nullptr);
    sources->setCurrentText(QStringLiteral("main_shaders/color.slang"));

    QAction* create = workspace.findChild<QAction*>(QStringLiteral("renderGraphNewSharedShaderFromSource"));
    REQUIRE(create != nullptr);
    CHECK(create->text() == QStringLiteral("New shared shader file…"));
    const QString file = QStringLiteral("main_shaders/common.luslh");
    const QString manifestFile = QStringLiteral("main.lushader.json");
    const QByteArray manifest = workspace.GetDocument().GetDraft(manifestFile);
    QTimer::singleShot(0, &workspace, [file]() {
        QDialog* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget());
        REQUIRE(dialog != nullptr);
        QComboBox* language = dialog->findChild<QComboBox*>(QStringLiteral("renderGraphSharedShaderLanguage"));
        QLineEdit* path = dialog->findChild<QLineEdit*>(QStringLiteral("renderGraphSharedShaderPath"));
        QPushButton* submit = dialog->findChild<QPushButton*>(QStringLiteral("renderGraphCreateSharedShader"));
        REQUIRE(language != nullptr);
        REQUIRE(path != nullptr);
        REQUIRE(submit != nullptr);
        CHECK(language->isEnabled() == true);
        CHECK(language->count() == 2);
        CHECK(language->currentText() == QStringLiteral("Slang include (.slang)"));
        CHECK(path->text() == QStringLiteral("main_shaders/shared.slang"));
        path->setText(QStringLiteral("main_shaders/common.slang"));
        language->setCurrentText(QStringLiteral("LUSL include (.luslh)"));
        CHECK(path->text() == file);
        submit->click();
    });
    create->trigger();

    CHECK(workspace.GetSourceFile() == file);
    CHECK(workspace.GetDocument().GetDraft(file).startsWith("#pragma once") == true);
    CHECK(workspace.GetDocument().GetDraft(manifestFile) == manifest);
    REQUIRE(workspace.Save() == true);
    RenderGraphDocument reopened;
    REQUIRE(reopened.Load(package, GetRootGraph()) == RenderGraphDocumentStatus::Ok);
    CHECK(reopened.GetDraft(file) == workspace.GetDocument().GetDraft(file));
}

TEST_CASE("Shaders table creates sources in a folder and renames or moves them with Properties hidden",
          "[editor][render-graph][pipeline][shader-move]")
{
    QTemporaryDir project;
    const QString package = MakePackage(project);
    RendererWorkspace workspace({});
    workspace.SetProject(project.path(), 1);
    REQUIRE(workspace.OpenGraph(QDir(package).filePath(GetRootGraph())) == true);
    workspace.SetLivePreview(false);
    workspace.findChild<QComboBox*>(QStringLiteral("renderGraphNewKind"))
        ->setCurrentText(QStringLiteral("ComputePipeline"));
    workspace.findChild<QPushButton*>(QStringLiteral("renderGraphAddNode"))->click();
    const QString created = QStringLiteral("passes/computepipeline_shader.lusl");
    const QString moved = QStringLiteral("passes/edges/edge_kernel.lusl");
    bool hasExercised = false;
    const auto exercise = [&workspace, &hasExercised, created, moved](QWidget& inoutHost) {
        RenderGraphPipelineEditor* editor = inoutHost.findChild<RenderGraphPipelineEditor*>();
        REQUIRE(editor != nullptr);
        QComboBox* folder = editor->findChild<QComboBox*>(QStringLiteral("renderGraphNewShaderFolder"));
        QPushButton* addShader = editor->findChild<QPushButton*>(QStringLiteral("renderGraphAdd_shaders"));
        QTableWidget* shaders = editor->findChild<QTableWidget*>(QStringLiteral("shaders"));
        REQUIRE(folder != nullptr);
        REQUIRE(addShader != nullptr);
        REQUIRE(shaders != nullptr);
        CHECK(folder->currentText().isEmpty() == true);
        CHECK(folder->findText(QStringLiteral("main_shaders")) >= 0);
        folder->setEditText(QStringLiteral("passes/"));
        addShader->click();
        REQUIRE(workspace.GetDocument().GetFiles().contains(created) == true);
        // Controls may be rebuilt after the edit; find them again on the same host.
        editor = inoutHost.findChild<RenderGraphPipelineEditor*>();
        REQUIRE(editor != nullptr);
        shaders = editor->findChild<QTableWidget*>(QStringLiteral("shaders"));
        REQUIRE(shaders != nullptr);
        shaders->setCurrentCell(0, 2);
        QLineEdit* source = editor->findChild<QLineEdit*>(QStringLiteral("renderGraphProgramSource"));
        QPushButton* move = editor->findChild<QPushButton*>(QStringLiteral("renderGraphMoveShaderSource"));
        REQUIRE(source != nullptr);
        REQUIRE(move != nullptr);
        CHECK(source->text() == created);
        QLineEdit* entry = editor->findChild<QLineEdit*>(QStringLiteral("renderGraphEntryPoint"));
        REQUIRE(entry != nullptr);
        CHECK(entry->text() == QStringLiteral("ShaderMain"));
        CHECK(entry->isReadOnly() == true);
        QComboBox* choices = editor->findChild<QComboBox*>(QStringLiteral("renderGraphEntryChoices"));
        QPushButton* addEntry = editor->findChild<QPushButton*>(QStringLiteral("renderGraphAddEntry"));
        QPushButton* deleteEntry = editor->findChild<QPushButton*>(QStringLiteral("renderGraphDeleteEntry"));
        QLabel* entryError = editor->findChild<QLabel*>(QStringLiteral("renderGraphEntryError"));
        REQUIRE(choices != nullptr);
        REQUIRE(addEntry != nullptr);
        REQUIRE(deleteEntry != nullptr);
        REQUIRE(entryError != nullptr);
        REQUIRE(choices->count() == 1);
        const auto enterName = [&workspace, addEntry](const QString& name) {
            QTimer::singleShot(0, &workspace, [name]() {
                QInputDialog* inputOrNull = qobject_cast<QInputDialog*>(QApplication::activeModalWidget());
                REQUIRE(inputOrNull != nullptr);
                inputOrNull->setTextValue(name);
                inputOrNull->accept();
            });
            addEntry->click();
        };
        const uint64 beforeEntry = workspace.GetDocument().GetRevision();
        enterName(QStringLiteral("ShaderMain"));
        CHECK(workspace.GetDocument().GetRevision() == beforeEntry);
        CHECK(entryError->text().contains(QStringLiteral("ShaderMain")) == true);
        enterName(QStringLiteral("SecondKernel"));
        REQUIRE(workspace.GetDocument().GetRevision() == beforeEntry + 1);
        CHECK(entryError->text().isEmpty() == true);
        CHECK(entry->text() == QStringLiteral("SecondKernel"));
        CHECK(workspace.GetDocument().GetDraft(created).contains("void SecondKernel()") == true);
        REQUIRE(choices->count() == 2);
        choices->setCurrentIndex(0);
        Q_EMIT choices->activated(0);
        CHECK(entry->text() == QStringLiteral("ShaderMain"));
        QTimer::singleShot(0, &workspace, []() {
            QWidget* dialogOrNull = QApplication::activeModalWidget();
            REQUIRE(dialogOrNull != nullptr);
            QComboBox* functions = dialogOrNull->findChild<QComboBox*>(QStringLiteral("renderGraphDeleteFunction"));
            QPushButton* confirm =
                dialogOrNull->findChild<QPushButton*>(QStringLiteral("renderGraphConfirmDeleteEntry"));
            REQUIRE(functions != nullptr);
            REQUIRE(confirm != nullptr);
            functions->setCurrentText(QStringLiteral("SecondKernel"));
            confirm->click();
        });
        deleteEntry->click();
        CHECK(choices->count() == 1);
        CHECK(workspace.GetDocument().GetDraft(created).contains("SecondKernel") == false);
        REQUIRE(move->isEnabled() == true);
        const uint64 revision = workspace.GetDocument().GetRevision();
        QTimer::singleShot(0, &workspace, [&workspace, revision, moved]() {
            QDialog* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget());
            REQUIRE(dialog != nullptr);
            QLineEdit* path = dialog->findChild<QLineEdit*>(QStringLiteral("renderGraphMoveShaderPath"));
            QLabel* problem = dialog->findChild<QLabel*>(QStringLiteral("renderGraphMoveShaderError"));
            QPushButton* apply = dialog->findChild<QPushButton*>(QStringLiteral("renderGraphApplyShaderMove"));
            REQUIRE(path != nullptr);
            REQUIRE(problem != nullptr);
            REQUIRE(apply != nullptr);
            CHECK(path->selectedText() == QStringLiteral("computepipeline_shader"));
            // A rejected path keeps the dialog open with the repair beside the field.
            path->setText(QStringLiteral("main_shaders/color.slang"));
            apply->click();
            CHECK(problem->text().isEmpty() == false);
            CHECK(QApplication::activeModalWidget() == dialog);
            CHECK(workspace.GetDocument().GetRevision() == revision);
            path->setText(moved);
            apply->click();
        });
        move->click();
        CHECK(workspace.GetDocument().GetFiles().contains(created) == false);
        CHECK(workspace.GetDocument().GetFiles().contains(moved) == true);
        CHECK(workspace.GetSelectedShaderSources() == QStringList{moved});
        hasExercised = true;
    };
    SECTION("Properties")
    {
        QWidget* properties = workspace.findChild<QWidget*>(QStringLiteral("renderGraphProperties"));
        REQUIRE(properties != nullptr);
        exercise(*properties);
    }
    SECTION("canvas with Properties hidden")
    {
        workspace.resize(1200, 800);
        workspace.show();
        QWidget* properties = workspace.findChild<QWidget*>(QStringLiteral("renderGraphProperties"));
        REQUIRE(properties != nullptr);
        properties->hide();
        QCoreApplication::processEvents();
        RenderGraphCanvas& canvas = workspace.GetCanvas();
        canvas.Rebuild();
        QTimer::singleShot(0, &canvas, [&canvas, &exercise, properties]() {
            QMenu* menu = qobject_cast<QMenu*>(QApplication::activePopupWidget());
            REQUIRE(menu != nullptr);
            QAction* edit = menu->findChild<QAction*>(QStringLiteral("renderGraphEditNodeAction"));
            REQUIRE(edit != nullptr);
            QTimer::singleShot(0, &canvas, [&exercise, properties]() {
                QDialog* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget());
                REQUIRE(dialog != nullptr);
                CHECK(properties->isVisible() == false);
                exercise(*dialog);
                dialog->reject();
            });
            menu->close();
            edit->trigger();
        });
        const QPoint point =
            canvas.mapFromScene(canvas.GetNodePosition(QStringLiteral("computepipeline")) + QPointF(20, 10));
        QContextMenuEvent context(QContextMenuEvent::Mouse, point, canvas.viewport()->mapToGlobal(point));
        QApplication::sendEvent(canvas.viewport(), &context);
    }
    REQUIRE(hasExercised == true);
    workspace.Undo();
    CHECK(workspace.GetDocument().GetFiles().contains(created) == true);
    workspace.Redo();
    REQUIRE(workspace.Save() == true);
    CHECK(QFileInfo::exists(QDir(package).filePath(moved)) == true);
    CHECK(QFileInfo::exists(QDir(package).filePath(created)) == false);
}

TEST_CASE("Source renames or moves the shown shader file and keeps showing it", "[editor][render-graph][shader-move]")
{
    QTemporaryDir project;
    const QString package = MakePackage(project);
    RendererWorkspace workspace({});
    workspace.SetProject(project.path(), 1);
    REQUIRE(workspace.OpenGraph(QDir(package).filePath(GetRootGraph())) == true);
    workspace.SetLivePreview(false);
    REQUIRE(workspace.ShowSourceView() == true);
    QComboBox* sources = workspace.findChild<QComboBox*>(QStringLiteral("renderGraphSourceFile"));
    REQUIRE(sources != nullptr);
    const QString original = QStringLiteral("main_shaders/color.slang");
    const QString destination = QStringLiteral("raster/color.slang");
    sources->setCurrentText(original);
    QAction* move = workspace.findChild<QAction*>(QStringLiteral("renderGraphMoveShaderFromSource"));
    REQUIRE(move != nullptr);
    QTimer::singleShot(0, &workspace, [destination]() {
        QDialog* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget());
        REQUIRE(dialog != nullptr);
        QLineEdit* path = dialog->findChild<QLineEdit*>(QStringLiteral("renderGraphMoveShaderPath"));
        QPushButton* apply = dialog->findChild<QPushButton*>(QStringLiteral("renderGraphApplyShaderMove"));
        REQUIRE(path != nullptr);
        REQUIRE(apply != nullptr);
        path->setText(destination);
        apply->click();
    });
    move->trigger();
    CHECK(workspace.GetSourceFile() == destination);
    CHECK(sources->findText(original) < 0);
    CHECK(workspace.GetDocument().GetDraft(QStringLiteral("main.lushader.json")).contains(destination.toUtf8()) ==
          true);
    workspace.Undo();
    CHECK(workspace.GetDocument().GetFiles().contains(original) == true);
}

TEST_CASE("Shader API can upgrade a legacy callback and undo the complete edit",
          "[editor][render-graph][shader-creation]")
{
    QTemporaryDir project;
    const QDir package(MakePackage(project));
    const QString file = QStringLiteral("main_shaders/edges.lusl");
    const QString manifest = QStringLiteral("main.lushader.json");
    const QByteArray source = QByteArrayLiteral(
        "#include \"scene_shader.luslh\"\n"
        "float32x3 ShaderMain(in SceneContext scene, in RayLaunch launch, inout RayQueryContext queries)\n"
        "{ return float32x3(0); }\n");
    WriteFile(package.filePath(file), source);
    QJsonObject descriptor = QJsonDocument::fromJson(ReadFile(package.filePath(manifest))).object();
    QJsonArray programs = descriptor.value(QStringLiteral("programs")).toArray();
    programs.append(QJsonObject{
        {QStringLiteral("id"), QStringLiteral("Edges")},
        {QStringLiteral("stage"), QStringLiteral("compute")},
        {QStringLiteral("input"), QStringLiteral("RayLaunch")},
        {QStringLiteral("output"), QStringLiteral("Radiance")},
        {QStringLiteral("function"), QStringLiteral("ShaderMain")},
        {QStringLiteral("source"), file},
        {QStringLiteral("graph_resources"), false},
    });
    descriptor.insert(QStringLiteral("programs"), programs);
    const QByteArray manifestBytes = QJsonDocument(descriptor).toJson();
    WriteFile(package.filePath(manifest), manifestBytes);

    RendererWorkspace workspace({});
    workspace.SetProject(project.path(), 1);
    REQUIRE(workspace.OpenGraph(package.filePath(GetRootGraph())) == true);
    workspace.SetLivePreview(false);
    REQUIRE(workspace.ShowSourceView() == true);
    QComboBox* sources = workspace.findChild<QComboBox*>(QStringLiteral("renderGraphSourceFile"));
    REQUIRE(sources != nullptr);
    sources->setCurrentText(file);
    QPushButton* api = workspace.findChild<QPushButton*>(QStringLiteral("renderGraphShaderApiToggle"));
    QPushButton* add = workspace.findChild<QPushButton*>(QStringLiteral("renderGraphAddShaderBufferAccess"));
    REQUIRE(api != nullptr);
    REQUIRE(add != nullptr);
    api->setChecked(true);
    REQUIRE(add->isHidden() == false);

    const uint64 revision = workspace.GetDocument().GetRevision();
    QTimer::singleShot(0, &workspace, []() {
        QMessageBox* dialog = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
        REQUIRE(dialog != nullptr);
        dialog->reject();
    });
    add->click();
    CHECK(workspace.GetDocument().GetRevision() == revision);

    QTimer::singleShot(0, &workspace, []() {
        QMessageBox* dialog = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
        REQUIRE(dialog != nullptr);
        CHECK(dialog->defaultButton() == dialog->button(QMessageBox::Cancel));
        for (QAbstractButton* button : dialog->buttons())
        {
            if (dialog->buttonRole(button) == QMessageBox::AcceptRole)
            {
                button->click();
                return;
            }
        }
        dialog->reject();
    });
    add->click();
    const QByteArray updated = workspace.GetDocument().GetDraft(file);
    CHECK(updated.contains("#include \"graph_resources.luslh\"") == true);
    CHECK(updated.contains("in ShaderMainResources resources)") == true);
    CHECK(workspace.GetDocument().GetDraft(manifest).contains("graph_resources") == false);
    CHECK(workspace.GetDocument().GetRevision() == revision + 1);
    CHECK(ReadFile(package.filePath(file)) == source);
    workspace.Undo();
    CHECK(workspace.GetDocument().GetDraft(file) == source);
    CHECK(workspace.GetDocument().GetDraft(manifest) == manifestBytes);
    workspace.Redo();
    REQUIRE(workspace.Save() == true);
    CHECK(ReadFile(package.filePath(file)) == updated);
}

TEST_CASE("Creating a shared shader can link its include in the same undo step",
          "[editor][render-graph][shader-creation]")
{
    QTemporaryDir project;
    const QString package = MakePackage(project);
    RendererWorkspace workspace({});
    workspace.SetProject(project.path(), 1);
    REQUIRE(workspace.OpenGraph(QDir(package).filePath(GetRootGraph())) == true);
    workspace.SetLivePreview(false);
    REQUIRE(workspace.ShowSourceView() == true);
    QComboBox* sources = workspace.findChild<QComboBox*>(QStringLiteral("renderGraphSourceFile"));
    REQUIRE(sources != nullptr);
    const QString target = QStringLiteral("main_shaders/color.slang");
    const QString header = QStringLiteral("main_shaders/shared.slang");
    sources->setCurrentText(target);
    const QByteArray before = workspace.GetDocument().GetDraft(target);
    QAction* create = workspace.findChild<QAction*>(QStringLiteral("renderGraphNewSharedShaderFromSource"));
    REQUIRE(create != nullptr);
    QTimer::singleShot(0, &workspace, []() {
        QDialog* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget());
        REQUIRE(dialog != nullptr);
        QCheckBox* include = dialog->findChild<QCheckBox*>(QStringLiteral("renderGraphIncludeNewSharedShader"));
        QPushButton* submit = dialog->findChild<QPushButton*>(QStringLiteral("renderGraphCreateSharedShader"));
        REQUIRE(include != nullptr);
        REQUIRE(submit != nullptr);
        REQUIRE(include->isEnabled() == true);
        REQUIRE(include->isChecked() == true);
        submit->click();
    });
    create->trigger();
    CHECK(workspace.GetDocument().GetDraft(target) == QByteArrayLiteral("#include \"shared.slang\"\n") + before);
    CHECK(workspace.GetDocument().GetFiles().contains(header) == true);
    workspace.Undo();
    CHECK(workspace.GetDocument().GetDraft(target) == before);
    CHECK(workspace.GetDocument().GetFiles().contains(header) == false);
}

TEST_CASE("structured buffer fields edit on canvas with Properties hidden and undo", "[editor][render-graph][storage]")
{
    QTemporaryDir project;
    const QString package = MakePackage(project);
    RendererWorkspace workspace({});
    workspace.SetProject(project.path(), 1);
    REQUIRE(workspace.OpenGraph(QDir(package).filePath(GetRootGraph())) == true);
    workspace.SetLivePreview(false);
    QComboBox* kindsOrNull = workspace.findChild<QComboBox*>(QStringLiteral("renderGraphNewKind"));
    REQUIRE(kindsOrNull != nullptr);
    kindsOrNull->setCurrentText(QStringLiteral("StructuredBuffer"));
    workspace.findChild<QPushButton*>(QStringLiteral("renderGraphAddNode"))->click();
    const QString identity = QStringLiteral("structuredbuffer");
    REQUIRE(workspace.SelectNode(GetRootGraph(), GetDefaultConfiguration(), identity) == true);
    RenderGraphNodePorts ports;
    REQUIRE(GetRenderGraphNodePorts(workspace.GetDocument(),
                                    QJsonObject{{QStringLiteral("kind"), QStringLiteral("StructuredBuffer")}},
                                    ports) == true);
    REQUIRE(ports.Outputs.size() == 1);
    CHECK(ports.Outputs[0].Type == QStringLiteral("Buffer"));
    workspace.resize(1200, 800);
    workspace.show();
    QWidget* propertiesOrNull = workspace.findChild<QWidget*>(QStringLiteral("renderGraphProperties"));
    REQUIRE(propertiesOrNull != nullptr);
    propertiesOrNull->hide();
    QCoreApplication::processEvents();
    RenderGraphCanvas& canvas = workspace.GetCanvas();
    canvas.Rebuild();
    QTimer::singleShot(0, &canvas, [&canvas, propertiesOrNull]() {
        QMenu* menuOrNull = qobject_cast<QMenu*>(QApplication::activePopupWidget());
        REQUIRE(menuOrNull != nullptr);
        QAction* editOrNull = menuOrNull->findChild<QAction*>(QStringLiteral("renderGraphEditNodeAction"));
        REQUIRE(editOrNull != nullptr);
        QTimer::singleShot(0, &canvas, [propertiesOrNull]() {
            QDialog* dialogOrNull = qobject_cast<QDialog*>(QApplication::activeModalWidget());
            REQUIRE(dialogOrNull != nullptr);
            CHECK(propertiesOrNull->isHidden() == true);
            QSpinBox* strideOrNull = dialogOrNull->findChild<QSpinBox*>(QStringLiteral("renderGraphField_stride"));
            REQUIRE(strideOrNull != nullptr);
            strideOrNull->setValue(32);
            Q_EMIT strideOrNull->editingFinished();
            QLineEdit* countOrNull = dialogOrNull->findChild<QLineEdit*>(QStringLiteral("renderGraphField_count"));
            REQUIRE(countOrNull != nullptr);
            countOrNull->setText(QStringLiteral("1024"));
            Q_EMIT countOrNull->editingFinished();
            dialogOrNull->accept();
        });
        menuOrNull->close();
        editOrNull->trigger();
    });
    const QPoint point = canvas.mapFromScene(canvas.GetNodePosition(identity) + QPointF(20, 10));
    QContextMenuEvent event(QContextMenuEvent::Mouse, point, canvas.viewport()->mapToGlobal(point));
    QApplication::sendEvent(canvas.viewport(), &event);
    CHECK(workspace.GetDocument().GetDraft(GetRootGraph()).contains("1024") == true);
    workspace.Undo();
    CHECK(workspace.GetDocument().GetDraft(GetRootGraph()).contains("ColorTarget") == true);
    workspace.Redo();
    REQUIRE(workspace.Save() == true);
}

TEST_CASE("accumulation limits edit through canvas and Properties with undo and save",
          "[editor][render-graph][accumulation]")
{
    QTemporaryDir project;
    const QString package = MakePackage(project);
    RendererWorkspace workspace({});
    workspace.SetProject(project.path(), 1);
    REQUIRE(workspace.OpenGraph(QDir(package).filePath(GetRootGraph())) == true);
    workspace.SetLivePreview(false);
    QComboBox* kinds = workspace.findChild<QComboBox*>(QStringLiteral("renderGraphNewKind"));
    QPushButton* add = workspace.findChild<QPushButton*>(QStringLiteral("renderGraphAddNode"));
    REQUIRE(kinds != nullptr);
    REQUIRE(add != nullptr);
    kinds->setCurrentText(QStringLiteral("Accumulate"));
    add->click();
    REQUIRE(workspace.SelectNode(GetRootGraph(), GetDefaultConfiguration(), QStringLiteral("accumulate")) == true);
    CHECK(workspace.GetCanvas().GetPortPosition(QStringLiteral("accumulate.color"), true).isNull() == false);
    CHECK(workspace.GetCanvas().GetPortPosition(QStringLiteral("accumulate.color"), false).isNull() == false);
    const auto exercise = [&workspace](QWidget& inoutFields) {
        QSpinBox* sampleLimit = inoutFields.findChild<QSpinBox*>(QStringLiteral("renderGraphField_samples"));
        REQUIRE(sampleLimit != nullptr);
        const uint64 revision = workspace.GetDocument().GetRevision();
        sampleLimit->setValue(4095);
        Q_EMIT sampleLimit->editingFinished();
        CHECK(workspace.GetDocument().GetRevision() == revision + 1);
        CHECK(workspace.GetDocument().GetDraft(GetRootGraph()).contains("4095") == true);
        workspace.Undo();
        CHECK(workspace.GetDocument().GetDraft(GetRootGraph()).contains("4095") == false);
        workspace.Redo();
        CHECK(workspace.GetDocument().GetDraft(GetRootGraph()).contains("4095") == true);
        REQUIRE(workspace.Save() == true);
    };
    QWidget* properties = workspace.findChild<QWidget*>(QStringLiteral("renderGraphProperties"));
    REQUIRE(properties != nullptr);
    SECTION("Properties")
    {
        exercise(*properties);
    }
    SECTION("canvas with Properties hidden")
    {
        workspace.resize(1200, 800);
        workspace.show();
        properties->hide();
        QCoreApplication::processEvents();
        RenderGraphCanvas& canvas = workspace.GetCanvas();
        canvas.Rebuild();
        QTimer::singleShot(0, &canvas, [&canvas, &exercise, properties]() {
            QMenu* menu = qobject_cast<QMenu*>(QApplication::activePopupWidget());
            REQUIRE(menu != nullptr);
            QAction* edit = menu->findChild<QAction*>(QStringLiteral("renderGraphEditNodeAction"));
            REQUIRE(edit != nullptr);
            QTimer::singleShot(0, &canvas, [&exercise, properties]() {
                QDialog* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget());
                REQUIRE(dialog != nullptr);
                CHECK(properties->isVisible() == false);
                exercise(*dialog);
                dialog->reject();
            });
            menu->close();
            edit->trigger();
        });
        const QPoint point =
            canvas.mapFromScene(canvas.GetNodePosition(QStringLiteral("accumulate")) + QPointF(20, 10));
        QContextMenuEvent context(QContextMenuEvent::Mouse, point, canvas.viewport()->mapToGlobal(point));
        QApplication::sendEvent(canvas.viewport(), &context);
    }
    RenderGraphDocument reopened;
    REQUIRE(reopened.Load(package, GetRootGraph()) == RenderGraphDocumentStatus::Ok);
    CHECK(reopened.GetDraft(GetRootGraph()) == workspace.GetDocument().GetDraft(GetRootGraph()));
}

TEST_CASE("Switch selects a wired color input from Properties and the canvas without rewiring",
          "[editor][render-graph][switch-node]")
{
    QTemporaryDir project;
    const QString package = MakePackage(project);
    RendererWorkspace workspace({});
    workspace.SetProject(project.path(), 1);
    REQUIRE(workspace.OpenGraph(QDir(package).filePath(GetRootGraph())) == true);
    workspace.SetLivePreview(false);
    QComboBox* kindsOrNull = workspace.findChild<QComboBox*>(QStringLiteral("renderGraphNewKind"));
    QPushButton* addOrNull = workspace.findChild<QPushButton*>(QStringLiteral("renderGraphAddNode"));
    REQUIRE(kindsOrNull != nullptr);
    REQUIRE(addOrNull != nullptr);
    kindsOrNull->setCurrentText(QStringLiteral("Switch"));
    addOrNull->click();
    const QString identity = QStringLiteral("switch");
    const QString file = GetRootGraph();
    const QString configuration = GetDefaultConfiguration();
    REQUIRE(workspace.SelectNode(file, configuration, identity) == true);
    RenderGraphDocument& document = workspace.GetDocument();
    QWidget* propertiesOrNull = workspace.findChild<QWidget*>(QStringLiteral("renderGraphProperties"));
    REQUIRE(propertiesOrNull != nullptr);
    QSpinBox* countOrNull = propertiesOrNull->findChild<QSpinBox*>(QStringLiteral("renderGraphField_input_count"));
    REQUIRE(countOrNull != nullptr);
    CHECK(countOrNull->value() == 2);
    countOrNull->setValue(3);
    Q_EMIT countOrNull->editingFinished();
    REQUIRE(FindNode(document, identity).value(QStringLiteral("input_count")).toInt() == 3);
    REQUIRE(document.Connect(file, configuration, QStringLiteral("raster.color"), QStringLiteral("switch.input1")) ==
            RenderGraphDocumentStatus::Ok);
    REQUIRE(document.Connect(file, configuration, QStringLiteral("color.texture"), QStringLiteral("switch.input3")) ==
            RenderGraphDocumentStatus::Ok);
    REQUIRE(document.ReplaceConnection(file,
                                       configuration,
                                       QStringLiteral("switch.color"),
                                       QStringLiteral("output.texture")) == RenderGraphDocumentStatus::Ok);
    REQUIRE(workspace.SelectNode(file, configuration, identity) == true);
    countOrNull = propertiesOrNull->findChild<QSpinBox*>(QStringLiteral("renderGraphField_input_count"));
    REQUIRE(countOrNull != nullptr);
    CHECK(countOrNull->minimum() == 3);
    QComboBox* selectionOrNull = propertiesOrNull->findChild<QComboBox*>(QStringLiteral("renderGraphField_selected"));
    REQUIRE(selectionOrNull != nullptr);
    CHECK(selectionOrNull->currentText().contains(QStringLiteral("raster.color")) == true);
    const QJsonObject original = GetConfiguration(document, file, configuration);
    selectionOrNull->setCurrentIndex(2);
    Q_EMIT selectionOrNull->activated(2);
    CHECK(FindNode(document, identity).value(QStringLiteral("selected")).toInt() == 3);
    CHECK(InspectRenderGraphActivity(document, file, configuration).value(QStringLiteral("raster")).Activity ==
          RenderGraphActivity::Inactive);
    CHECK(InspectRenderGraphActivity(document, file, configuration).value(identity).Label ==
          QStringLiteral("Needs color source"));
    workspace.resize(1200, 800);
    workspace.show();
    propertiesOrNull->hide();
    QCoreApplication::processEvents();
    RenderGraphCanvas& canvas = workspace.GetCanvas();
    canvas.Rebuild();
    REQUIRE(canvas.GetPortPosition(QStringLiteral("switch.input3"), false).isNull() == false);
    QTimer::singleShot(0, &canvas, []() {
        QMenu* menuOrNull = qobject_cast<QMenu*>(QApplication::activePopupWidget());
        REQUIRE(menuOrNull != nullptr);
        QAction* firstOrNull = menuOrNull->findChild<QAction*>(QStringLiteral("renderGraphSwitchInput1"));
        QAction* thirdOrNull = menuOrNull->findChild<QAction*>(QStringLiteral("renderGraphSwitchInput3"));
        REQUIRE(firstOrNull != nullptr);
        REQUIRE(thirdOrNull != nullptr);
        CHECK(thirdOrNull->isChecked() == true);
        CHECK(firstOrNull->text().contains(QStringLiteral("raster.color")) == true);
        menuOrNull->close();
        firstOrNull->trigger();
    });
    const QPoint point = canvas.mapFromScene(canvas.GetNodePosition(identity) + QPointF(20, 10));
    QContextMenuEvent context(QContextMenuEvent::Mouse, point, canvas.viewport()->mapToGlobal(point));
    QApplication::sendEvent(canvas.viewport(), &context);
    CHECK(GetConfiguration(document, file, configuration) == original);
    workspace.Undo();
    CHECK(FindNode(document, identity).value(QStringLiteral("selected")).toInt() == 3);
    workspace.Redo();
    QTimer::singleShot(0, &canvas, [&canvas, propertiesOrNull]() {
        QMenu* menuOrNull = qobject_cast<QMenu*>(QApplication::activePopupWidget());
        REQUIRE(menuOrNull != nullptr);
        QAction* editOrNull = menuOrNull->findChild<QAction*>(QStringLiteral("renderGraphEditNodeAction"));
        REQUIRE(editOrNull != nullptr);
        QTimer::singleShot(0, &canvas, [propertiesOrNull]() {
            QDialog* dialogOrNull = qobject_cast<QDialog*>(QApplication::activeModalWidget());
            REQUIRE(dialogOrNull != nullptr);
            CHECK(propertiesOrNull->isVisible() == false);
            const QString field = QStringLiteral("renderGraphField_selected");
            QComboBox* selectOrNull = dialogOrNull->findChild<QComboBox*>(field);
            REQUIRE(selectOrNull != nullptr);
            Q_EMIT selectOrNull->activated(1);
            const QString problem = QStringLiteral("renderGraphSwitchProblem");
            QLabel* messageOrNull = dialogOrNull->findChild<QLabel*>(problem);
            REQUIRE(messageOrNull != nullptr);
            CHECK(messageOrNull->text().contains(QStringLiteral("switch.input2")) == true);
            selectOrNull = dialogOrNull->findChild<QComboBox*>(field);
            REQUIRE(selectOrNull != nullptr);
            Q_EMIT selectOrNull->activated(0);
            CHECK(dialogOrNull->findChild<QLabel*>(problem) == nullptr);
            dialogOrNull->accept();
        });
        menuOrNull->close();
        editOrNull->trigger();
    });
    QContextMenuEvent details(QContextMenuEvent::Mouse, point, canvas.viewport()->mapToGlobal(point));
    QApplication::sendEvent(canvas.viewport(), &details);
    REQUIRE(workspace.Save() == true);
    RenderGraphDocument reopened;
    REQUIRE(reopened.Load(package, file) == RenderGraphDocumentStatus::Ok);
    CHECK(GetConfiguration(reopened, file, configuration) == original);
}

TEST_CASE("disabling a node keeps its settings and wires through canvas and Properties",
          "[editor][render-graph][disable-node]")
{
    QTemporaryDir project;
    const QString package = MakePackage(project);
    RendererWorkspace workspace({});
    workspace.SetProject(project.path(), 1);
    REQUIRE(workspace.OpenGraph(QDir(package).filePath(GetRootGraph())) == true);
    workspace.SetLivePreview(false);
    QComboBox* kinds = workspace.findChild<QComboBox*>(QStringLiteral("renderGraphNewKind"));
    QPushButton* add = workspace.findChild<QPushButton*>(QStringLiteral("renderGraphAddNode"));
    REQUIRE(kinds != nullptr);
    REQUIRE(add != nullptr);
    kinds->setCurrentText(QStringLiteral("ToneMap"));
    add->click();
    REQUIRE(workspace.SelectNode(GetRootGraph(), GetDefaultConfiguration(), QStringLiteral("tonemap")) == true);
    const auto findNode = [&workspace]() {
        QJsonObject graph;
        REQUIRE(workspace.GetDocument().GetGraph(GetRootGraph(), graph) == true);
        const QJsonArray nodes = graph.value(QStringLiteral("configurations"))
                                     .toArray()
                                     .at(0)
                                     .toObject()
                                     .value(QStringLiteral("nodes"))
                                     .toArray();
        for (const QJsonValueConstRef node : nodes)
        {
            if (node.toObject().value(QStringLiteral("id")).toString() == QStringLiteral("tonemap"))
            {
                return node.toObject();
            }
        }
        return QJsonObject{};
    };
    QWidget* properties = workspace.findChild<QWidget*>(QStringLiteral("renderGraphProperties"));
    REQUIRE(properties != nullptr);
    QCheckBox* enabled = properties->findChild<QCheckBox*>(QStringLiteral("renderGraphField_enabled"));
    REQUIRE(enabled != nullptr);
    CHECK(enabled->isChecked() == true);
    CHECK(findNode().contains(QStringLiteral("enabled")) == false);
    const uint64 revision = workspace.GetDocument().GetRevision();
    enabled->setChecked(false);
    CHECK(workspace.GetDocument().GetRevision() == revision + 1);
    CHECK(findNode().value(QStringLiteral("enabled")) == QJsonValue(false));
    CHECK(findNode().value(QStringLiteral("exposure")).toDouble() == 1);
    CHECK(IsRenderGraphNodeEnabled(findNode()) == false);
    workspace.Undo();
    CHECK(findNode().contains(QStringLiteral("enabled")) == false);
    workspace.Redo();
    CHECK(IsRenderGraphNodeEnabled(findNode()) == false);

    // The canvas context menu reflects and clears the same authored field without Properties.
    workspace.resize(1200, 800);
    workspace.show();
    properties->hide();
    QCoreApplication::processEvents();
    RenderGraphCanvas& canvas = workspace.GetCanvas();
    canvas.Rebuild();
    bool wasChecked = false;
    QTimer::singleShot(0, &canvas, [&wasChecked]() {
        QMenu* menu = qobject_cast<QMenu*>(QApplication::activePopupWidget());
        REQUIRE(menu != nullptr);
        QAction* disable = menu->findChild<QAction*>(QStringLiteral("renderGraphDisableNodeAction"));
        REQUIRE(disable != nullptr);
        wasChecked = disable->isChecked();
        menu->close();
        disable->trigger();
    });
    const QPoint point = canvas.mapFromScene(canvas.GetNodePosition(QStringLiteral("tonemap")) + QPointF(20, 10));
    QContextMenuEvent context(QContextMenuEvent::Mouse, point, canvas.viewport()->mapToGlobal(point));
    QApplication::sendEvent(canvas.viewport(), &context);
    CHECK(wasChecked == true);
    CHECK(findNode().contains(QStringLiteral("enabled")) == false);
    CHECK(IsRenderGraphNodeEnabled(findNode()) == true);
    REQUIRE(workspace.Save() == true);
    RenderGraphDocument reopened;
    REQUIRE(reopened.Load(package, GetRootGraph()) == RenderGraphDocumentStatus::Ok);
    CHECK(reopened.GetDraft(GetRootGraph()) == workspace.GetDocument().GetDraft(GetRootGraph()));
}

TEST_CASE("Subgraph toggles preserve the whole instance and its wires on every editing surface",
          "[editor][render-graph][disable-node]")
{
    QTemporaryDir project;
    const QString package = MakePackage(project);
    RendererWorkspace workspace({});
    workspace.SetProject(project.path(), 1);
    REQUIRE(workspace.OpenGraph(QDir(package).filePath(GetRootGraph())) == true);
    workspace.SetLivePreview(false);
    const QString identity = QStringLiteral("raster");
    REQUIRE(workspace.SelectNode(GetRootGraph(), GetDefaultConfiguration(), identity) == true);
    QWidget* propertiesOrNull = workspace.findChild<QWidget*>(QStringLiteral("renderGraphProperties"));
    REQUIRE(propertiesOrNull != nullptr);
    workspace.resize(1200, 800);
    workspace.show();
    propertiesOrNull->hide();
    QCoreApplication::processEvents();
    RenderGraphCanvas& canvas = workspace.GetCanvas();
    canvas.Rebuild();
    const RenderGraphDocument& document = workspace.GetDocument();
    const QJsonObject original = FindNode(document, identity);
    REQUIRE(original.value(QStringLiteral("kind")) == QStringLiteral("Subgraph"));
    const QJsonObject configuration = GetConfiguration(document, GetRootGraph(), GetDefaultConfiguration());
    const QByteArray library = document.GetDraft(GetLibrary());
    const uint64 revision = document.GetRevision();
    const auto openMenu = [&canvas, &identity]() {
        const QPoint point = canvas.mapFromScene(canvas.GetNodePosition(identity) + QPointF(20, 10));
        QContextMenuEvent context(QContextMenuEvent::Mouse, point, canvas.viewport()->mapToGlobal(point));
        QApplication::sendEvent(canvas.viewport(), &context);
    };
    QTimer::singleShot(0, &canvas, []() {
        QMenu* menuOrNull = qobject_cast<QMenu*>(QApplication::activePopupWidget());
        REQUIRE(menuOrNull != nullptr);
        QAction* actionOrNull = menuOrNull->findChild<QAction*>(QStringLiteral("renderGraphDisableNodeAction"));
        REQUIRE(actionOrNull != nullptr);
        CHECK(actionOrNull->isChecked() == false);
        CHECK(actionOrNull->toolTip().contains(QStringLiteral("nested")) == true);
        menuOrNull->close();
        actionOrNull->trigger();
    });
    openMenu();
    CHECK(document.GetRevision() == revision + 1);
    QJsonObject disabled = original;
    disabled.insert(QStringLiteral("enabled"), false);
    CHECK(FindNode(document, identity) == disabled);
    workspace.Undo();
    CHECK(GetConfiguration(document, GetRootGraph(), GetDefaultConfiguration()) == configuration);
    workspace.Redo();
    REQUIRE(workspace.Save() == true);
    RenderGraphDocument reopened;
    REQUIRE(reopened.Load(package, GetRootGraph()) == RenderGraphDocumentStatus::Ok);
    CHECK(FindNode(reopened, identity) == disabled);
    CHECK(reopened.GetDraft(GetLibrary()) == library);
    CHECK(GetConfiguration(reopened, GetRootGraph(), GetDefaultConfiguration()).value(QStringLiteral("edges")) ==
          configuration.value(QStringLiteral("edges")));

    QTimer::singleShot(0, &canvas, [&canvas, propertiesOrNull]() {
        QMenu* menuOrNull = qobject_cast<QMenu*>(QApplication::activePopupWidget());
        REQUIRE(menuOrNull != nullptr);
        QAction* editOrNull = menuOrNull->findChild<QAction*>(QStringLiteral("renderGraphEditNodeAction"));
        REQUIRE(editOrNull != nullptr);
        QTimer::singleShot(0, &canvas, [propertiesOrNull]() {
            QDialog* dialogOrNull = qobject_cast<QDialog*>(QApplication::activeModalWidget());
            REQUIRE(dialogOrNull != nullptr);
            CHECK(propertiesOrNull->isVisible() == false);
            QCheckBox* enabledOrNull = dialogOrNull->findChild<QCheckBox*>(QStringLiteral("renderGraphField_enabled"));
            REQUIRE(enabledOrNull != nullptr);
            CHECK(enabledOrNull->isChecked() == false);
            QLabel* explanationOrNull =
                dialogOrNull->findChild<QLabel*>(QStringLiteral("renderGraphDisabledExplanation"));
            REQUIRE(explanationOrNull != nullptr);
            CHECK(explanationOrNull->text().contains(QStringLiteral("uninitialized target color.texture")) == true);
            CHECK(explanationOrNull->text().contains(QStringLiteral("Re-enable raster")) == true);
            enabledOrNull->click();
            CHECK(dialogOrNull->findChild<QLabel*>(QStringLiteral("renderGraphDisabledExplanation")) == nullptr);
            dialogOrNull->accept();
        });
        menuOrNull->close();
        editOrNull->trigger();
    });
    openMenu();
    CHECK(GetConfiguration(document, GetRootGraph(), GetDefaultConfiguration()) == configuration);
    propertiesOrNull->show();
    QCheckBox* enabledOrNull = propertiesOrNull->findChild<QCheckBox*>(QStringLiteral("renderGraphField_enabled"));
    REQUIRE(enabledOrNull != nullptr);
    CHECK(enabledOrNull->isChecked() == true);
    enabledOrNull->click();
    CHECK(FindNode(document, identity) == disabled);
    CHECK(document.GetDraft(GetRootGraph()) == reopened.GetDraft(GetRootGraph()));
}

TEST_CASE("disabling an Export node keeps its type and wire", "[editor][render-graph][disable-node]")
{
    QTemporaryDir project;
    const QString package = MakePackage(project);
    RendererWorkspace workspace({});
    workspace.SetProject(project.path(), 1);
    REQUIRE(workspace.OpenGraph(QDir(package).filePath(GetRootGraph())) == true);
    workspace.SetLivePreview(false);
    REQUIRE(workspace.SelectNode(GetRootGraph(), GetDefaultConfiguration(), QStringLiteral("output")) == true);
    const QJsonObject original = FindNode(workspace.GetDocument(), QStringLiteral("output"));
    const QJsonArray edges = GetConfiguration(workspace.GetDocument(), GetRootGraph(), GetDefaultConfiguration())
                                 .value(QStringLiteral("edges"))
                                 .toArray();
    QWidget* properties = workspace.findChild<QWidget*>(QStringLiteral("renderGraphProperties"));
    REQUIRE(properties != nullptr);
    QCheckBox* enabled = properties->findChild<QCheckBox*>(QStringLiteral("renderGraphField_enabled"));
    REQUIRE(enabled != nullptr);
    CHECK(enabled->isChecked() == true);
    CHECK(enabled->toolTip().contains(QStringLiteral("no root")) == true);
    enabled->setChecked(false);
    QJsonObject disabled = FindNode(workspace.GetDocument(), QStringLiteral("output"));
    CHECK(IsRenderGraphNodeEnabled(disabled) == false);
    CHECK(disabled.take(QStringLiteral("enabled")) == QJsonValue(false));
    CHECK(disabled == original);
    CHECK(GetConfiguration(workspace.GetDocument(), GetRootGraph(), GetDefaultConfiguration())
              .value(QStringLiteral("edges"))
              .toArray() == edges);
    workspace.Undo();
    CHECK(FindNode(workspace.GetDocument(), QStringLiteral("output")) == original);
}

TEST_CASE("tone mapping exposure and implicit curve edit through canvas and Properties with undo and save",
          "[editor][render-graph][tone-mapping]")
{
    QTemporaryDir project;
    const QString package = MakePackage(project);
    RendererWorkspace workspace({});
    workspace.SetProject(project.path(), 1);
    REQUIRE(workspace.OpenGraph(QDir(package).filePath(GetRootGraph())) == true);
    workspace.SetLivePreview(false);
    QComboBox* kinds = workspace.findChild<QComboBox*>(QStringLiteral("renderGraphNewKind"));
    QPushButton* add = workspace.findChild<QPushButton*>(QStringLiteral("renderGraphAddNode"));
    REQUIRE(kinds != nullptr);
    REQUIRE(add != nullptr);
    kinds->setCurrentText(QStringLiteral("ToneMap"));
    add->click();
    QJsonObject toneMap = FindNode(workspace.GetDocument(), QStringLiteral("tonemap"));
    toneMap.remove(QStringLiteral("curve"));
    REQUIRE(workspace.GetDocument().ReplaceNode(GetRootGraph(), GetDefaultConfiguration(), toneMap) ==
            RenderGraphDocumentStatus::Ok);
    REQUIRE(workspace.SelectNode(GetRootGraph(), GetDefaultConfiguration(), QStringLiteral("tonemap")) == true);
    CHECK(workspace.GetCanvas().GetPortPosition(QStringLiteral("tonemap.color"), true).isNull() == false);
    CHECK(workspace.GetCanvas().GetPortPosition(QStringLiteral("tonemap.color"), false).isNull() == false);
    const auto exercise = [&workspace](QWidget& inoutFields) {
        QDoubleSpinBox* exposure = inoutFields.findChild<QDoubleSpinBox*>(QStringLiteral("renderGraphField_exposure"));
        REQUIRE(exposure != nullptr);
        const uint64 revision = workspace.GetDocument().GetRevision();
        exposure->setValue(2.25);
        Q_EMIT exposure->editingFinished();
        CHECK(workspace.GetDocument().GetRevision() == revision + 1);
        CHECK(workspace.GetDocument().GetDraft(GetRootGraph()).contains("2.25") == true);
        workspace.Undo();
        CHECK(workspace.GetDocument().GetDraft(GetRootGraph()).contains("2.25") == false);
        workspace.Redo();
        CHECK(workspace.GetDocument().GetDraft(GetRootGraph()).contains("2.25") == true);

        const QString curveField = QStringLiteral("curve");
        const QString toneMapId = QStringLiteral("tonemap");
        CHECK(FindNode(workspace.GetDocument(), toneMapId).contains(curveField) == false);
        QComboBox* curveOrNull = inoutFields.findChild<QComboBox*>(QStringLiteral("renderGraphField_curve"));
        REQUIRE(curveOrNull != nullptr);
        CHECK(curveOrNull->currentText() == QStringLiteral("Reinhard"));
        curveOrNull->setCurrentText(QStringLiteral("PbrNeutral"));
        Q_EMIT curveOrNull->activated(curveOrNull->currentIndex());
        CHECK(FindNode(workspace.GetDocument(), toneMapId).value(curveField).toString() ==
              QStringLiteral("PbrNeutral"));
        workspace.Undo();
        CHECK(FindNode(workspace.GetDocument(), toneMapId).contains(curveField) == false);
        workspace.Redo();
        CHECK(FindNode(workspace.GetDocument(), toneMapId).value(curveField).toString() ==
              QStringLiteral("PbrNeutral"));
        REQUIRE(workspace.Save() == true);
    };
    QWidget* properties = workspace.findChild<QWidget*>(QStringLiteral("renderGraphProperties"));
    REQUIRE(properties != nullptr);
    SECTION("Properties")
    {
        exercise(*properties);
    }
    SECTION("canvas with Properties hidden")
    {
        workspace.resize(1200, 800);
        workspace.show();
        properties->hide();
        QCoreApplication::processEvents();
        RenderGraphCanvas& canvas = workspace.GetCanvas();
        canvas.Rebuild();
        QTimer::singleShot(0, &canvas, [&canvas, &exercise, properties]() {
            QMenu* menu = qobject_cast<QMenu*>(QApplication::activePopupWidget());
            REQUIRE(menu != nullptr);
            QAction* edit = menu->findChild<QAction*>(QStringLiteral("renderGraphEditNodeAction"));
            REQUIRE(edit != nullptr);
            QTimer::singleShot(0, &canvas, [&exercise, properties]() {
                QDialog* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget());
                REQUIRE(dialog != nullptr);
                CHECK(properties->isVisible() == false);
                exercise(*dialog);
                dialog->reject();
            });
            menu->close();
            edit->trigger();
        });
        const QPoint point = canvas.mapFromScene(canvas.GetNodePosition(QStringLiteral("tonemap")) + QPointF(20, 10));
        QContextMenuEvent context(QContextMenuEvent::Mouse, point, canvas.viewport()->mapToGlobal(point));
        QApplication::sendEvent(canvas.viewport(), &context);
    }
    RenderGraphDocument reopened;
    REQUIRE(reopened.Load(package, GetRootGraph()) == RenderGraphDocumentStatus::Ok);
    CHECK(reopened.GetDraft(GetRootGraph()) == workspace.GetDocument().GetDraft(GetRootGraph()));
}

TEST_CASE("antialiasing mode edits through canvas and Properties with undo and save",
          "[editor][render-graph][antialiasing]")
{
    QTemporaryDir project;
    const QString package = MakePackage(project);
    RendererWorkspace workspace({});
    workspace.SetProject(project.path(), 1);
    REQUIRE(workspace.OpenGraph(QDir(package).filePath(GetRootGraph())) == true);
    workspace.SetLivePreview(false);
    QComboBox* kinds = workspace.findChild<QComboBox*>(QStringLiteral("renderGraphNewKind"));
    QPushButton* add = workspace.findChild<QPushButton*>(QStringLiteral("renderGraphAddNode"));
    REQUIRE(kinds != nullptr);
    REQUIRE(add != nullptr);
    kinds->setCurrentText(QStringLiteral("Antialias"));
    add->click();
    const auto getMode = [&workspace]() {
        return FindNode(workspace.GetDocument(), QStringLiteral("antialias")).value(QStringLiteral("mode")).toString();
    };
    CHECK(getMode() == QStringLiteral("Fast"));
    REQUIRE(workspace.SelectNode(GetRootGraph(), GetDefaultConfiguration(), QStringLiteral("antialias")) == true);
    CHECK(workspace.GetCanvas().GetPortPosition(QStringLiteral("antialias.color"), true).isNull() == false);
    CHECK(workspace.GetCanvas().GetPortPosition(QStringLiteral("antialias.color"), false).isNull() == false);
    const auto exercise = [&workspace, &getMode](QWidget& inoutFields) {
        QComboBox* modesOrNull = inoutFields.findChild<QComboBox*>(QStringLiteral("renderGraphField_mode"));
        REQUIRE(modesOrNull != nullptr);
        REQUIRE(modesOrNull->count() == 3);
        CHECK(modesOrNull->itemText(0) == QStringLiteral("Off"));
        CHECK(modesOrNull->itemText(1) == QStringLiteral("Fast"));
        CHECK(modesOrNull->itemText(2) == QStringLiteral("Balanced"));
        CHECK(modesOrNull->currentText() == QStringLiteral("Fast"));
        const uint64 revision = workspace.GetDocument().GetRevision();
        modesOrNull->setCurrentText(QStringLiteral("Balanced"));
        Q_EMIT modesOrNull->activated(modesOrNull->currentIndex());
        CHECK(workspace.GetDocument().GetRevision() == revision + 1);
        CHECK(getMode() == QStringLiteral("Balanced"));
        // A raster mode edit also writes attachment operations, which the compiler rejects on this node.
        CHECK(FindNode(workspace.GetDocument(), QStringLiteral("antialias")).keys() ==
              QStringList{QStringLiteral("id"), QStringLiteral("kind"), QStringLiteral("mode")});
        workspace.Undo();
        CHECK(getMode() == QStringLiteral("Fast"));
        workspace.Redo();
        CHECK(getMode() == QStringLiteral("Balanced"));
        REQUIRE(workspace.Save() == true);
    };
    QWidget* properties = workspace.findChild<QWidget*>(QStringLiteral("renderGraphProperties"));
    REQUIRE(properties != nullptr);
    SECTION("Properties")
    {
        exercise(*properties);
    }
    SECTION("canvas with Properties hidden")
    {
        workspace.resize(1200, 800);
        workspace.show();
        properties->hide();
        QCoreApplication::processEvents();
        RenderGraphCanvas& canvas = workspace.GetCanvas();
        canvas.Rebuild();
        QTimer::singleShot(0, &canvas, [&canvas, &exercise, properties]() {
            QMenu* menu = qobject_cast<QMenu*>(QApplication::activePopupWidget());
            REQUIRE(menu != nullptr);
            QAction* edit = menu->findChild<QAction*>(QStringLiteral("renderGraphEditNodeAction"));
            REQUIRE(edit != nullptr);
            QTimer::singleShot(0, &canvas, [&exercise, properties]() {
                QDialog* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget());
                REQUIRE(dialog != nullptr);
                CHECK(properties->isVisible() == false);
                exercise(*dialog);
                dialog->reject();
            });
            menu->close();
            edit->trigger();
        });
        const QPoint point = canvas.mapFromScene(canvas.GetNodePosition(QStringLiteral("antialias")) + QPointF(20, 10));
        QContextMenuEvent context(QContextMenuEvent::Mouse, point, canvas.viewport()->mapToGlobal(point));
        QApplication::sendEvent(canvas.viewport(), &context);
    }
    RenderGraphDocument reopened;
    REQUIRE(reopened.Load(package, GetRootGraph()) == RenderGraphDocumentStatus::Ok);
    CHECK(reopened.GetDraft(GetRootGraph()) == workspace.GetDocument().GetDraft(GetRootGraph()));
}

TEST_CASE("OIDN processing quality edits through canvas and Properties with undo and save",
          "[editor][render-graph][denoising]")
{
    QTemporaryDir project;
    const QString package = MakePackage(project);
    RendererWorkspace workspace({});
    workspace.SetProject(project.path(), 1);
    REQUIRE(workspace.OpenGraph(QDir(package).filePath(GetRootGraph())) == true);
    workspace.SetLivePreview(false);
    QComboBox* kinds = workspace.findChild<QComboBox*>(QStringLiteral("renderGraphNewKind"));
    QPushButton* add = workspace.findChild<QPushButton*>(QStringLiteral("renderGraphAddNode"));
    REQUIRE(kinds != nullptr);
    REQUIRE(add != nullptr);
    kinds->setCurrentText(QStringLiteral("Denoise"));
    add->click();
    REQUIRE(workspace.SelectNode(GetRootGraph(), GetDefaultConfiguration(), QStringLiteral("denoise")) == true);
    CHECK(workspace.GetCanvas().GetPortPosition(QStringLiteral("denoise.color"), true).isNull() == false);
    CHECK(workspace.GetCanvas().GetPortPosition(QStringLiteral("denoise.color"), false).isNull() == false);
    const auto exercise = [&workspace](QWidget& inoutFields) {
        QComboBox* qualityOrNull = inoutFields.findChild<QComboBox*>(QStringLiteral("renderGraphField_quality"));
        REQUIRE(qualityOrNull != nullptr);
        CHECK(qualityOrNull->count() == 3);
        const uint64 revision = workspace.GetDocument().GetRevision();
        qualityOrNull->setCurrentText(QStringLiteral("High"));
        Q_EMIT qualityOrNull->activated(qualityOrNull->currentIndex());
        CHECK(workspace.GetDocument().GetRevision() == revision + 1);
        CHECK(workspace.GetDocument().GetDraft(GetRootGraph()).contains("High") == true);
        workspace.Undo();
        CHECK(workspace.GetDocument().GetDraft(GetRootGraph()).contains("High") == false);
        workspace.Redo();
        CHECK(workspace.GetDocument().GetDraft(GetRootGraph()).contains("High") == true);
        REQUIRE(workspace.Save() == true);
    };
    QWidget* properties = workspace.findChild<QWidget*>(QStringLiteral("renderGraphProperties"));
    REQUIRE(properties != nullptr);
    SECTION("Properties")
    {
        exercise(*properties);
    }
    SECTION("canvas with Properties hidden")
    {
        workspace.resize(1200, 800);
        workspace.show();
        properties->hide();
        QCoreApplication::processEvents();
        RenderGraphCanvas& canvas = workspace.GetCanvas();
        canvas.Rebuild();
        QTimer::singleShot(0, &canvas, [&canvas, &exercise, properties]() {
            QMenu* menu = qobject_cast<QMenu*>(QApplication::activePopupWidget());
            REQUIRE(menu != nullptr);
            QAction* edit = menu->findChild<QAction*>(QStringLiteral("renderGraphEditNodeAction"));
            REQUIRE(edit != nullptr);
            QTimer::singleShot(0, &canvas, [&exercise, properties]() {
                QDialog* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget());
                REQUIRE(dialog != nullptr);
                CHECK(properties->isVisible() == false);
                exercise(*dialog);
                dialog->reject();
            });
            menu->close();
            edit->trigger();
        });
        const QPoint point = canvas.mapFromScene(canvas.GetNodePosition(QStringLiteral("denoise")) + QPointF(20, 10));
        QContextMenuEvent context(QContextMenuEvent::Mouse, point, canvas.viewport()->mapToGlobal(point));
        QApplication::sendEvent(canvas.viewport(), &context);
    }
    RenderGraphDocument reopened;
    REQUIRE(reopened.Load(package, GetRootGraph()) == RenderGraphDocumentStatus::Ok);
    CHECK(reopened.GetDraft(GetRootGraph()) == workspace.GetDocument().GetDraft(GetRootGraph()));
}

TEST_CASE("scene compute nodes are authored on the canvas with Properties hidden",
          "[editor][render-graph][pipeline][scene-compute]")
{
    QTemporaryDir project;
    const QString package = MakePackage(project);
    RendererWorkspace workspace({});
    workspace.SetProject(project.path(), 1);
    REQUIRE(workspace.OpenGraph(QDir(package).filePath(GetRootGraph())) == true);
    workspace.SetLivePreview(false);
    QComboBox* kindsOrNull = workspace.findChild<QComboBox*>(QStringLiteral("renderGraphNewKind"));
    REQUIRE(kindsOrNull != nullptr);
    kindsOrNull->setCurrentText(QStringLiteral("ComputePipeline"));
    workspace.findChild<QPushButton*>(QStringLiteral("renderGraphAddNode"))->click();
    const QString identity = QStringLiteral("computepipeline");
    REQUIRE(workspace.SelectNode(GetRootGraph(), GetDefaultConfiguration(), identity) == true);
    const auto getNode = [&workspace, &identity]() {
        const QJsonObject graph = QJsonDocument::fromJson(workspace.GetDocument().GetDraft(GetRootGraph())).object();
        for (const QJsonValueConstRef configuration : graph.value(QStringLiteral("configurations")).toArray())
        {
            for (const QJsonValueConstRef node : configuration.toObject().value(QStringLiteral("nodes")).toArray())
            {
                if (node.toObject().value(QStringLiteral("id")).toString() == identity)
                {
                    return node.toObject();
                }
            }
        }
        return QJsonObject{};
    };
    // New generic compute nodes keep the generic defaults.
    CHECK(getNode().value(QStringLiteral("state")).toObject() ==
          QJsonObject{{QStringLiteral("group_size"), QJsonArray{1, 1, 1}}});
    const QByteArray generic = workspace.GetDocument().GetDraft(GetRootGraph());
    workspace.resize(1200, 800);
    workspace.show();
    QWidget* propertiesOrNull = workspace.findChild<QWidget*>(QStringLiteral("renderGraphProperties"));
    REQUIRE(propertiesOrNull != nullptr);
    propertiesOrNull->hide();
    QCoreApplication::processEvents();
    RenderGraphCanvas& canvas = workspace.GetCanvas();
    canvas.Rebuild();
    // The follow-up runs inside a modal dialog the action opens; actions without one ignore it.
    const auto openMenu = [&canvas, &identity](const QString& action, const auto& afterTrigger) {
        QTimer::singleShot(0, &canvas, [&canvas, action, afterTrigger]() {
            QMenu* menuOrNull = qobject_cast<QMenu*>(QApplication::activePopupWidget());
            REQUIRE(menuOrNull != nullptr);
            QAction* actionOrNull = menuOrNull->findChild<QAction*>(action);
            REQUIRE(actionOrNull != nullptr);
            REQUIRE(actionOrNull->isEnabled() == true);
            QTimer::singleShot(0, &canvas, afterTrigger);
            menuOrNull->close();
            actionOrNull->trigger();
        });
        const QPoint point = canvas.mapFromScene(canvas.GetNodePosition(identity) + QPointF(20, 10));
        QContextMenuEvent event(QContextMenuEvent::Mouse, point, canvas.viewport()->mapToGlobal(point));
        QApplication::sendEvent(canvas.viewport(), &event);
    };
    const uint64 revision = workspace.GetDocument().GetRevision();
    openMenu(QStringLiteral("renderGraphAddSceneInputsAction"), []() {});
    CHECK(workspace.GetDocument().GetRevision() == revision + 1);
    const QJsonObject converted = getNode();
    CHECK(converted.value(QStringLiteral("inputs")).toArray().at(0).toObject().value(QStringLiteral("type")) ==
          QStringLiteral("Scene"));
    CHECK(converted.value(QStringLiteral("state")).toObject().isEmpty() == true);
    CHECK(converted.value(QStringLiteral("invocation")).toObject().value(QStringLiteral("dimensions")) ==
          QStringLiteral("ColorTarget"));
    CHECK(canvas.GetPortPosition(identity + QStringLiteral(".scene"), false).isNull() == false);
    CHECK(canvas.GetPortPosition(identity + QStringLiteral(".view"), false).isNull() == false);
    openMenu(QStringLiteral("renderGraphEditNodeAction"), [&workspace, propertiesOrNull, revision]() {
        QDialog* dialogOrNull = qobject_cast<QDialog*>(QApplication::activeModalWidget());
        REQUIRE(dialogOrNull != nullptr);
        CHECK(propertiesOrNull->isHidden() == true);
        QTabWidget* partsOrNull = dialogOrNull->findChild<QTabWidget*>(QStringLiteral("renderGraphPipelineParts"));
        REQUIRE(partsOrNull != nullptr);
        QComboBox* modeOrNull = dialogOrNull->findChild<QComboBox*>(QStringLiteral("rayLaunchSizeMode"));
        REQUIRE(modeOrNull != nullptr);
        for (int32 part = 0; part < partsOrNull->count(); ++part)
        {
            if (partsOrNull->tabText(part) == QStringLiteral("Invocation"))
            {
                partsOrNull->setCurrentIndex(part);
            }
        }
        REQUIRE(modeOrNull->isVisible() == true);
        CHECK(modeOrNull->currentText() == QStringLiteral("Match color target"));
        modeOrNull->setCurrentText(QStringLiteral("Explicit size"));
        const QSpinBox* depthOrNull = dialogOrNull->findChild<QSpinBox*>(QStringLiteral("rayLaunchDimension2"));
        REQUIRE(depthOrNull != nullptr);
        CHECK(depthOrNull->value() == 1);
        CHECK(depthOrNull->isEnabled() == false);
        CHECK(workspace.GetDocument().GetRevision() == revision + 2);
        CHECK(workspace.GetDocument().GetDraft(GetRootGraph()).contains("ColorTarget") == false);
        for (int32 part = 0; part < partsOrNull->count(); ++part)
        {
            if (partsOrNull->tabText(part) == QStringLiteral("Writable Resources"))
            {
                partsOrNull->setCurrentIndex(part);
            }
        }
        QPushButton* addResourceOrNull =
            dialogOrNull->findChild<QPushButton*>(QStringLiteral("renderGraphAdd_outputs"));
        REQUIRE(addResourceOrNull != nullptr);
        addResourceOrNull->click();
        QComboBox* textureAccessOrNull =
            dialogOrNull->findChild<QComboBox*>(QStringLiteral("renderGraphWritableTextureAccess"));
        REQUIRE(textureAccessOrNull != nullptr);
        REQUIRE(textureAccessOrNull->isVisible() == true);
        textureAccessOrNull->setCurrentText(QStringLiteral("Shader read/write"));
        CHECK(modeOrNull->currentText() == QStringLiteral("Explicit size"));
        CHECK(workspace.GetDocument().GetRevision() == revision + 4);
        CHECK(workspace.GetDocument().GetDraft(GetRootGraph()).contains("ShaderReadWrite") == true);
        QTableWidget* outputsOrNull = dialogOrNull->findChild<QTableWidget*>(QStringLiteral("outputs"));
        REQUIRE(outputsOrNull != nullptr);
        const int32 loadColumn =
            static_cast<int32>(outputsOrNull->property("fields").toStringList().indexOf(QStringLiteral("load")));
        QComboBox* loadOrNull = qobject_cast<QComboBox*>(outputsOrNull->cellWidget(0, loadColumn));
        REQUIRE(loadOrNull != nullptr);
        CHECK(loadOrNull->isEnabled() == true);
        CHECK(loadOrNull->count() == 2);
        loadOrNull->setCurrentText(QStringLiteral("Clear"));
        CHECK(workspace.GetDocument().GetRevision() == revision + 5);
        QGroupBox* advancedOrNull = dialogOrNull->findChild<QGroupBox*>(QStringLiteral("renderGraphComputeAdvanced"));
        REQUIRE(advancedOrNull != nullptr);
        CHECK(advancedOrNull->isChecked() == false);
        advancedOrNull->setChecked(true);
        CHECK(workspace.GetDocument().GetRevision() == revision + 6);
        CHECK(workspace.GetDocument().GetDraft(GetRootGraph()).contains("group_size") == true);
        dialogOrNull->accept();
    });
    const QJsonObject edited = getNode();
    CHECK(edited.value(QStringLiteral("invocation")).toObject().value(QStringLiteral("dimensions")).isArray() == true);
    const QJsonObject texture = edited.value(QStringLiteral("outputs")).toArray().at(0).toObject();
    CHECK(texture.value(QStringLiteral("access")) == QStringLiteral("ShaderReadWrite"));
    CHECK(texture.value(QStringLiteral("load")) == QStringLiteral("Clear"));
    CHECK(texture.value(QStringLiteral("store")) == QStringLiteral("Store"));
    CHECK(edited.value(QStringLiteral("state")).toObject() ==
          QJsonObject{{QStringLiteral("group_size"), QJsonArray{64, 1, 1}}});
    CHECK(workspace.GetDocument().GetRevision() == revision + 6);
    workspace.Undo();
    workspace.Undo();
    workspace.Undo();
    workspace.Undo();
    workspace.Undo();
    workspace.Undo();
    CHECK(workspace.GetDocument().GetDraft(GetRootGraph()) == generic);
    workspace.Redo();
    workspace.Redo();
    workspace.Redo();
    workspace.Redo();
    workspace.Redo();
    workspace.Redo();
    CHECK(getNode() == edited);
    REQUIRE(workspace.Save() == true);
    RenderGraphDocument reopened;
    REQUIRE(reopened.Load(package, GetRootGraph()) == RenderGraphDocumentStatus::Ok);
    CHECK(reopened.GetDraft(GetRootGraph()) == workspace.GetDocument().GetDraft(GetRootGraph()));
}

TEST_CASE("node Properties fit the Properties dock without running past its right edge",
          "[editor][render-graph][canvas][properties-layout]")
{
    // The Properties dock on a 1470-point MacBook Air display opens about this wide.
    constexpr int32 MACBOOK_AIR_PROPERTIES_WIDTH = 300;
    constexpr int32 DOCK_HEIGHT = 700;
    constexpr int32 SETTLE_TIMEOUT_MILLISECONDS = 2000;
    // A per-pixel hit buffer feeding a compute pipeline and a ray pipeline: tables, parts, options and invocation.
    QTemporaryDir project;
    const QDir source(QStringLiteral(LUDUS_EDITOR_PROJECT_ROOT "/tests/sdk_consumer/rg2/compute_mixed"));
    const QString package = QDir(project.path()).filePath(QStringLiteral("graphs"));
    WriteFile(QDir(package).filePath(GetRootGraph()), ReadFile(source.filePath(GetRootGraph())));
    for (const QString& file : QDir(source.filePath(QStringLiteral("main_shaders"))).entryList(QDir::Files))
    {
        WriteFile(QDir(package).filePath(QStringLiteral("main_shaders/") + file),
                  ReadFile(source.filePath(QStringLiteral("main_shaders/") + file)));
    }
    QByteArray manifest = ReadFile(source.filePath(QStringLiteral("main.lushader.json.in")));
    manifest.replace("@RG2_TEST_PROFILES@", "[\"metal\", \"wgsl\"]");
    WriteFile(QDir(package).filePath(QStringLiteral("main.lushader.json")), manifest);
    RendererWorkspace workspace({});
    workspace.SetProject(project.path(), 1);
    REQUIRE(workspace.OpenGraph(QDir(package).filePath(GetRootGraph())) == true);
    workspace.SetLivePreview(false);
    QWidget dock;
    QVBoxLayout* dockLayout = new QVBoxLayout(&dock);
    dockLayout->setContentsMargins(0, 0, 0, 0);
    QScrollArea* propertiesOrNull = qobject_cast<QScrollArea*>(workspace.TakeInspectorPanel(&dock));
    REQUIRE(propertiesOrNull != nullptr);
    QScrollArea& properties = *propertiesOrNull;
    dockLayout->addWidget(&properties);
    dock.show();
    const QJsonArray nodes = GetConfiguration(workspace.GetDocument(), GetRootGraph(), GetDefaultConfiguration())
                                 .value(QStringLiteral("nodes"))
                                 .toArray();
    REQUIRE(nodes.isEmpty() == false);
    bool hasPipeline = false;
    for (const int32 width : {WORLD_PROPERTIES_MINIMUM_WIDTH, MACBOOK_AIR_PROPERTIES_WIDTH})
    {
        dock.resize(width, DOCK_HEIGHT);
        for (const QJsonValueConstRef value : nodes)
        {
            const QString identity = value.toObject().value(QStringLiteral("id")).toString();
            REQUIRE(workspace.SelectNode(GetRootGraph(), GetDefaultConfiguration(), identity) == true);
            QTabWidget* partsOrNull = properties.findChild<QTabWidget*>(QStringLiteral("renderGraphPipelineParts"));
            hasPipeline = hasPipeline == true || partsOrNull != nullptr;
            const int32 partCount = partsOrNull == nullptr ? 1 : partsOrNull->count();
            for (int32 part = 0; part < partCount; ++part)
            {
                if (partsOrNull != nullptr)
                {
                    partsOrNull->setCurrentIndex(part);
                }
                INFO("Dock width " << width << ", node " << identity.toStdString() << ", part " << part);
                // Let the rebuilt rows post and run their layout requests before measuring.
                QCoreApplication::processEvents();
                QCoreApplication::processEvents();
                CHECK(QTest::qWaitFor(
                          [&properties]() { return properties.widget()->width() <= properties.viewport()->width(); },
                          SETTLE_TIMEOUT_MILLISECONDS) == true);
                // Every control ends inside the panel; a table's cells scroll inside the table itself.
                for (const QWidget* child : properties.widget()->findChildren<QWidget*>())
                {
                    bool isInsideItemView = false;
                    for (const QWidget* ancestorOrNull = child->parentWidget(); ancestorOrNull != nullptr;
                         ancestorOrNull = ancestorOrNull->parentWidget())
                    {
                        isInsideItemView = isInsideItemView == true ||
                                           qobject_cast<const QAbstractItemView*>(ancestorOrNull) != nullptr;
                    }
                    if (child->isVisible() == false || isInsideItemView == true)
                    {
                        continue;
                    }
                    INFO(child->metaObject()->className() << " " << child->objectName().toStdString() << " "
                                                          << child->property("text").toString().toStdString());
                    CHECK(child->mapTo(properties.viewport(), QPoint(child->width(), 0)).x() <=
                          properties.viewport()->width());
                }
            }
        }
    }
    CHECK(hasPipeline == true);
}
