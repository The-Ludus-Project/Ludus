#include "internal/render_graph_canvas.h"
#include "internal/editor_icons.h"
#include "internal/render_graph_canvas_feedback.h"
#include "internal/render_graph_comments.h"
#include "internal/render_graph_diagnostics.h"
#include "internal/render_graph_execution_plan.h"
#include "internal/render_graph_history.h"
#include "internal/render_graph_layout.h"
#include "internal/render_graph_navigation.h"
#include "internal/render_graph_new_input.h"
#include "internal/render_graph_node_ports.h"
#include "internal/render_graph_pipeline_node.h"
#include "internal/render_graph_reroutes.h"
#include "internal/render_graph_resource_inspection.h"
#include "internal/render_graph_resources.h"
#include "internal/render_graph_scene_bundle.h"
#include "internal/render_graph_shader_usages.h"
#include "internal/render_graph_stage_bar.h"
#include "internal/render_graph_upscale_node.h"
#include "internal/theme_colour.h"

#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/sort.hpp>
#include <ludus/foundation/math/scalar.hpp>

#include <QAction>
#include <QApplication>
#include <QBrush>
#include <QColor>
#include <QContextMenuEvent>
#include <QCursor>
#include <QFocusEvent>
#include <QFont>
#include <QFontMetricsF>
#include <QFrame>
#include <QGraphicsEllipseItem>
#include <QGraphicsPathItem>
#include <QGraphicsRectItem>
#include <QGraphicsScene>
#include <QGraphicsSimpleTextItem>
#include <QGraphicsTextItem>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QIcon>
#include <QJsonArray>
#include <QKeyEvent>
#include <QKeySequence>
#include <QLabel>
#include <QLineF>
#include <QMenu>
#include <QMouseEvent>
#include <QNativeGestureEvent>
#include <QPaintEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPalette>
#include <QPen>
#include <QPixmap>
#include <QPointingDevice>
#include <QPushButton>
#include <QResizeEvent>
#include <QRubberBand>
#include <QScrollBar>
#include <QSet>
#include <QShowEvent>
#include <QTimer>
#include <QToolBar>
#include <QToolButton>
#include <QWheelEvent>
#include <QWidgetAction>

#include <algorithm>
#include <cmath>
#include <iterator>
#include <utility>

namespace ludus::editor
{
using namespace foundation;
namespace
{
constexpr float64 NODE_BORDER_WIDTH = 1.5;
/// The minimap shrinks when the viewport is narrower or shorter than this many full map widths or heights.
constexpr int32 MINIMAP_SMALL_VIEWPORT_FACTOR = 4;
/// Below this many full map widths or heights the minimap hides, because even a smaller map crowds the graph.
constexpr int32 MINIMAP_HIDE_VIEWPORT_FACTOR = 2;
constexpr float64 FOCUSED_EDGE_WIDTH = 3;
constexpr float64 UNAVAILABLE_EDGE_WIDTH = 1.5;
constexpr float64 UNRELATED_EDGE_OPACITY = 0.12;
/// Resting wire width; focused wires use FOCUSED_EDGE_WIDTH, so the difference reads at a glance.
constexpr float64 RESTING_EDGE_WIDTH = 1.5;
/// A configuration with this many wires or more is dense: with nothing focused, ordinary wires rest at
/// DENSE_EDGE_OPACITY so cards and the hovered or selected card's wires stand out of the weave.
constexpr qsizetype DENSE_GRAPH_EDGE_COUNT = 40;
constexpr float64 DENSE_EDGE_OPACITY = 0.55;
/// In a dense configuration, resting wires are drawn finer than FOCUSED_EDGE_WIDTH and RESTING_EDGE_WIDTH, so many
/// of them read as a weave of hairlines instead of a thick tangle.
constexpr float64 DENSE_EDGE_WIDTH = 1;
/// Wires rest under the cards at the depth below; a focused wire is lifted over the resting ones (but still under
/// every card), so its whole path stays readable where it crosses dim wires.
constexpr float64 RESTING_EDGE_DEPTH = -1;
constexpr float64 FOCUSED_EDGE_DEPTH = -0.75;
/// A card with this many wires or more is a hub (scene, camera, view). Its wires rest dimmed until it is selected
/// or hovered, so the structure between ordinary cards stays readable instead of one fan of equal lines.
constexpr qsizetype HUB_EDGE_COUNT = 6;
constexpr float64 HUB_EDGE_OPACITY = 0.22;
constexpr float64 UNRELATED_NODE_OPACITY = 0.25;
constexpr float64 NODE_WIDTH = 190;
constexpr float64 FRAME_PADDING = 40;
constexpr float64 HEADER_HEIGHT = 26;
constexpr float64 PORT_SPACING = 22;
constexpr float64 PORT_RADIUS = 6;
constexpr float64 PORT_HIT_RADIUS = 11;
constexpr float64 NODE_PADDING = 8;
constexpr float64 COLUMN_SPACING = 250;
/// A wire spanning this much horizontal distance or more crosses several columns: in a dense configuration it
/// rests at LONG_EDGE_OPACITY_SHARE of the resting opacity, because these wires make most of the tangle while
/// the short wires between neighbouring cards carry the structure. Measured when wires are laid out, not per frame.
constexpr float64 LONG_EDGE_OPACITY_SHARE = 0.55;
constexpr float64 LONG_EDGE_SPAN = COLUMN_SPACING * 2;
/// In a dense configuration, wires from an output with at least BUNDLE_MINIMUM_WIRES share a straight stub: the
/// shorter of BUNDLE_STUB_LENGTH and BUNDLE_STUB_SHARE of the nearest consumer's gap, and never under
/// BUNDLE_MINIMUM_STUB, below which a bus line would not read.
constexpr qsizetype BUNDLE_MINIMUM_WIRES = 4;
constexpr float64 BUNDLE_STUB_LENGTH = 80;
constexpr float64 BUNDLE_STUB_SHARE = 0.4;
constexpr float64 BUNDLE_MINIMUM_STUB = 16;
/// What the wires leaving one output have in common, for bundling.
struct BundleStats final
{
    qsizetype WireCount = 0;
    float64 NearestGap = 0; ///< Horizontal gap of the nearest forward consumer; zero when there is none.
};
constexpr float64 ROW_SPACING = 140;
constexpr float64 EDGE_HIT_WIDTH = 8;
/// A wire leaves and enters its ports horizontally for this share of the horizontal gap it spans, so long wires
/// bend softly into shared horizontal runs instead of cutting across the graph as near-straight diagonals.
constexpr float64 CURVE_GAP_SHARE = 0.45;
/// Shortest and longest horizontal pull of a wire's control points.
constexpr float64 CURVE_OFFSET = 70;
constexpr float64 MAXIMUM_CURVE_OFFSET = 260;
/// In the overview (no port labels) of a dense graph the cards are the subject: resting wires recede further, and a
/// hovered or selected card's wires still come forward at full strength.
constexpr float64 OVERVIEW_EDGE_OPACITY = 0.32;
constexpr float64 OVERVIEW_HUB_EDGE_OPACITY = 0.14;
constexpr float64 ZOOM_STEP = 1.15;
constexpr float64 WHEEL_NOTCH = 120;
constexpr float64 SCROLL_PIXELS_PER_ZOOM_STEP = 40;
constexpr float64 PAN_PIXELS_PER_WHEEL_NOTCH = 60;
constexpr float64 MINIMUM_VIEW_SCALE = 0.01;
constexpr float64 MAXIMUM_VIEW_SCALE = 8;
// Keep restored centres representable by Qt's signed 32-bit scroll bars at every supported zoom.
constexpr float64 MAX_RESTORED_CENTRE_COORDINATE = static_cast<float64>(INT32_MAX) / MAXIMUM_VIEW_SCALE;
constexpr float64 DETAIL_VIEW_SCALE = 0.75;
constexpr float64 PORT_LABEL_VIEW_SCALE = 0.6;
constexpr float64 MINIMUM_TEXT_CARD_WIDTH = 60;
/// Card width in screen pixels below which even a shortened title cannot show a few letters. Down to this width a
/// card always names itself, so the overview is never a field of blank boxes.
constexpr float64 MINIMUM_TITLE_CARD_WIDTH = 40;
constexpr float64 MINIMUM_STATUS_CARD_HEIGHT = 38;
constexpr float64 MINIMUM_TITLE_PIXEL_HEIGHT = 14;
constexpr float64 MINIMUM_LABEL_PIXEL_HEIGHT = 12;
constexpr float64 PERCENT_SCALE = 100;
constexpr float64 SCENE_SCROLL_PADDING = 400;
constexpr float64 PORT_LABEL_GAP = 4;
constexpr int32 LABEL_POINT_SIZE = 9;
/// A Subgraph card takes its colour from the passes inside it; nested subgraphs are followed this deep.
constexpr int32 MAXIMUM_SUBGRAPH_QUEUE_DEPTH = 8;
/// Pixel density the colour legend's swatches are drawn at, at least.
constexpr float64 MINIMUM_SWATCH_PIXEL_RATIO = 2;
constexpr int32 MAX_CYCLE_SEARCH_STEPS = 1024;
constexpr float64 INACTIVE_OPACITY = 0.55;
/// The detailed view's activity caption and resource size share one row at the foot of the card, so a card is only
/// as tall as its title, its port rows and that row.
constexpr float64 FEEDBACK_HEIGHT = 22;
/// The resource size keeps at least this share of the feedback row when it and the activity caption do not both fit.
constexpr float64 MINIMUM_SIZE_SHARE = 0.4;
constexpr float64 LINK_HINT_WIDTH = 340;
constexpr float64 LINK_HINT_OFFSET = 16;
constexpr float64 NODE_ROW_GAP = 30;
// Clicking an output offers Quick Add for a node one ordinary column gap to its right.
constexpr float64 QUICK_ADD_PORT_GAP = COLUMN_SPACING - NODE_WIDTH;
/// Saved cards closer than this, in scene units, are nudged apart when a configuration is first shown; a tidy
/// layout with ordinary gaps is never touched. Smaller than NODE_ROW_GAP on purpose: only touching cards move.
constexpr float64 AUTHORED_CARD_MINIMUM_GAP = 12;
/// Widest the Tidy notice grows, in pixels; a narrower viewport wraps its text instead.
constexpr int32 TIDY_NOTICE_MAXIMUM_WIDTH = 760;
constexpr int32 NOTICE_MINIMUM_WIDTH = 300;
/// Below this many crossings a saved layout reads fine; Tidy layout is not worth suggesting.
constexpr int32 TIDY_MINIMUM_CROSSINGS = 20;
/// Tidy layout is suggested only when Auto Layout keeps at most this share of the current crossings.
constexpr float64 TIDY_REMAINING_SHARE = 0.5;
/// Reserved display key for configuration outputs; not a valid authored identifier.
[[nodiscard]] LUDUS_INLINE QString GetOutputsNode()
{
    return QStringLiteral("#outputs");
}
[[nodiscard]] LUDUS_INLINE QString GetInputNode()
{
    return QStringLiteral("input");
}

QColor GetNodeBackground()
{
    return GetCanvasColour(design::ThemeColour::SurfaceRaised);
}

QColor GetNodeBorder()
{
    return GetCanvasColour(design::ThemeColour::BorderSubtle);
}

/// The one selection amber shared with the viewport.
QColor GetSelectionColour()
{
    return GetCanvasColour(design::ThemeColour::SelectionAmber);
}

QColor GetEdgeColour()
{
    return GetCanvasColour(design::ThemeColour::TextSecondary);
}

QColor GetLinkAcceptColour()
{
    return GetCanvasColour(design::ThemeColour::StatusSuccess);
}

QColor GetLinkRejectColour()
{
    return GetCanvasColour(design::ThemeColour::StatusDanger);
}

QColor GetWarningColour()
{
    return GetCanvasColour(design::ThemeColour::StatusWarning);
}

QColor GetLabelColour()
{
    return GetCanvasColour(design::ThemeColour::TextHud);
}

/// Text drawn on a card: its title on the coloured header, its port names and captions on the body. One token that
/// holds WCAG AA on every card tint, and that a dimmed card keeps (see SetNodeOpacity).
QColor GetCardLabelColour()
{
    return GetCanvasColour(design::ThemeColour::TextGraphCard);
}

class LinkHintItem final : public QGraphicsTextItem
{
protected:
    void paint(QPainter* painter, const QStyleOptionGraphicsItem* option, QWidget* widgetOrNull) override
    {
        painter->fillRect(boundingRect(), GetNodeBackground());
        QGraphicsTextItem::paint(painter, option, widgetOrNull);
    }
};

/// Where a name may break between its lines: after a separator, or before a capital that follows a lower-case
/// letter or a digit ("RaoBlackwellMh" breaks as "Rao" / "BlackwellMh"). Zero is never a break.
bool IsTitleBreak(const QString& name, qsizetype index)
{
    if (index <= 0 || index >= name.size())
    {
        return false;
    }
    const QChar before = name.at(index - 1);
    const QChar after = name.at(index);
    return before == QLatin1Char('_') || before == QLatin1Char('-') || before == QLatin1Char('.') ||
           before == QLatin1Char(' ') ||
           (after.isUpper() == true && (before.isLower() == true || before.isDigit() == true));
}

/// A name too long for one line, put on up to maximumLines lines. Every line but the last is as long as fits and ends
/// at a break (or, for a word with no break, where it no longer fits); the last is shortened at its end. The name
/// always reads from its start.
QString WrapNodeName(const QFontMetricsF& metrics, const QString& name, float64 availableWidth, qsizetype maximumLines)
{
    QString remaining = name;
    QStringList lines;
    while (lines.size() + 1 < maximumLines && metrics.horizontalAdvance(remaining) > availableWidth)
    {
        qsizetype fitting = 0;
        while (fitting < remaining.size() && metrics.horizontalAdvance(remaining.left(fitting + 1)) <= availableWidth)
        {
            ++fitting;
        }
        fitting = qMax<qsizetype>(fitting, 1);
        qsizetype lineEnd = fitting;
        while (lineEnd > 0 && IsTitleBreak(remaining, lineEnd) == false)
        {
            --lineEnd;
        }
        lineEnd = lineEnd > 0 ? lineEnd : fitting;
        lines.append(remaining.left(lineEnd).trimmed());
        remaining = remaining.mid(lineEnd).trimmed();
    }
    lines.append(metrics.elidedText(remaining, Qt::ElideRight, availableWidth));
    return lines.join(QLatin1Char('\n'));
}

/// A node title is "name : kind". When both do not fit on one line, the name stays and the kind goes (it is in the
/// tooltip and the inspector). A name that still does not fit goes on a second line when the card has room for one
/// (maximumLines), and is shortened at its end only after that, so it always reads from its start
/// ("RaoBlackw…", never a clipped middle); the tooltip holds the full title.
QString FitNodeTitle(const QFontMetricsF& metrics, const QString& title, float64 availableWidth, qsizetype maximumLines)
{
    if (metrics.horizontalAdvance(title) <= availableWidth)
    {
        return title;
    }
    const qsizetype separator = title.indexOf(QStringLiteral(" : "));
    const QString name = separator > 0 ? title.left(separator) : title;
    return WrapNodeName(metrics, name, availableWidth, qMax<qsizetype>(maximumLines, 1));
}

enum class CanvasLabelRole : uint8
{
    Title,
    Annotation,
};

float64 ComputeCanvasLabelScale(const QFont& font, float64 viewScale, CanvasLabelRole role)
{
    const float64 minimumPixelHeight =
        role == CanvasLabelRole::Title ? MINIMUM_TITLE_PIXEL_HEIGHT : MINIMUM_LABEL_PIXEL_HEIGHT;
    return math::Max(1.0, minimumPixelHeight / (QFontMetricsF(font).height() * viewScale));
}

/// Titles may use at most this many lines, and only when the card's coloured header is tall enough for them.
constexpr qsizetype MAXIMUM_TITLE_LINES = 2;

/// How many lines of the title font, kept legible at viewScale, fit in a header this tall (scene units).
qsizetype GetTitleLineCapacity(const QFont& font, float64 viewScale, float64 headerHeight)
{
    const float64 lineHeight =
        QFontMetricsF(font).height() * ComputeCanvasLabelScale(font, viewScale, CanvasLabelRole::Title);
    return std::clamp(static_cast<qsizetype>(headerHeight / lineHeight), qsizetype{1}, MAXIMUM_TITLE_LINES);
}

// Compensate small labels in screen pixels while keeping their node-local geometry stable. Annotations are one line;
// a title may take up to maximumLines.
void SetScaledLabel(QGraphicsSimpleTextItem& inoutLabel,
                    const QString& text,
                    float64 viewScale,
                    CanvasLabelRole role,
                    float64 availableWidth,
                    qsizetype maximumLines = 1)
{
    const float64 labelScale = ComputeCanvasLabelScale(inoutLabel.font(), viewScale, role);
    inoutLabel.setScale(labelScale);
    const QFontMetricsF metrics(inoutLabel.font());
    inoutLabel.setText(role == CanvasLabelRole::Title
                           ? FitNodeTitle(metrics, text, availableWidth / labelScale, maximumLines)
                           : metrics.elidedText(text, Qt::ElideRight, availableWidth / labelScale));
}

QJsonObject FindConfiguration(const QJsonObject& graph, const QString& configuration)
{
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

QJsonObject FindNode(const QJsonObject& configuration, const QString& node)
{
    const QJsonArray nodes = configuration.value(QStringLiteral("nodes")).toArray();
    for (const QJsonValueConstRef value : nodes)
    {
        if (value.toObject().value(QStringLiteral("id")).toString() == node)
        {
            return value.toObject();
        }
    }
    return {};
}

/// Hide derived Scene bundle members of a collapsed node that nothing connects, as the canvas shows them.
void HideUnusedSceneMembers(const QJsonObject& record, const QJsonObject& node, RenderGraphNodePorts& inoutPorts)
{
    const QString identity = node.value(QStringLiteral("id")).toString();
    const QString kind = node.value(QStringLiteral("kind")).toString();
    const QJsonArray edges = record.value(QStringLiteral("edges")).toArray();
    const auto hide = [&identity, &kind, &node, &edges, &record](QVector<RenderGraphPort>& inoutList, bool isOutput) {
        for (qsizetype index = inoutList.size(); index > 0; --index)
        {
            const RenderGraphPort& port = inoutList.at(index - 1);
            if (IsSceneBundleMember(port) == false)
            {
                continue;
            }
            const bool isDerivedMember =
                kind == QStringLiteral("Scene") || GetSceneBundlePortType(node, port.Id).isEmpty() == false;
            if (isDerivedMember == false)
            {
                continue;
            }
            bool isConnected = false;
            for (const QJsonValueConstRef edge : edges)
            {
                isConnected = isConnected == true ||
                              edge.toObject()
                                      .value(isOutput == true ? QStringLiteral("from") : QStringLiteral("to"))
                                      .toString() == identity + QLatin1Char('.') + port.Id;
            }
            if (isOutput == true)
            {
                for (const QJsonValueConstRef output : record.value(QStringLiteral("outputs")).toArray())
                {
                    isConnected = isConnected == true || output.toObject().value(QStringLiteral("source")).toString() ==
                                                             identity + QLatin1Char('.') + port.Id;
                }
            }
            if (isConnected == false)
            {
                inoutList.removeAt(index - 1);
            }
        }
    };
    hide(inoutPorts.Inputs, false);
    hide(inoutPorts.Outputs, true);
}

QString FindType(const QVector<RenderGraphPort>& ports, const QString& port)
{
    for (const RenderGraphPort& candidate : ports)
    {
        if (candidate.Id == port)
        {
            return candidate.Type;
        }
    }
    return {};
}

QString GetEndpointNode(const QString& endpoint)
{
    return endpoint.section(QLatin1Char('.'), 0, 0);
}

QString GetEndpointPort(const QString& endpoint)
{
    return endpoint.section(QLatin1Char('.'), 1);
}

QColor GetDomainColor(RenderGraphDomain domain)
{
    switch (domain)
    {
        case RenderGraphDomain::SceneView:
            return GetCanvasColour(design::ThemeColour::GraphSceneView);
        case RenderGraphDomain::Execution:
            return GetCanvasColour(design::ThemeColour::GraphExecution);
        case RenderGraphDomain::Resource:
            return GetCanvasColour(design::ThemeColour::GraphResource);
        case RenderGraphDomain::Subgraph:
            return GetCanvasColour(design::ThemeColour::GraphSubgraph);
        case RenderGraphDomain::Interface:
            return GetCanvasColour(design::ThemeColour::GraphInterface);
    }
    return GetCanvasColour(design::ThemeColour::GraphInterface);
}

QColor GetTypeColor(const QString& type)
{
    if (type.startsWith(QStringLiteral("Scene")) == true || type == QStringLiteral("View"))
    {
        return {120, 170, 230};
    }
    if (type == QStringLiteral("DepthTexture"))
    {
        return {200, 200, 200};
    }
    return {120, 210, 140};
}

/// The kind of GPU work a pass does, which colours its card header. Ordered by weight: a Subgraph card shows the
/// heaviest work inside it, so a subgraph that traces any rays reads as ray tracing.
enum class PassQueue : uint8
{
    None,
    Raster,
    Compute,
    RayTracing,
};

PassQueue GetPassQueue(const QString& kind)
{
    if (kind == QStringLiteral("GraphicsPipeline") || kind == QStringLiteral("Raster"))
    {
        return PassQueue::Raster;
    }
    if (kind == QStringLiteral("ComputePipeline"))
    {
        return PassQueue::Compute;
    }
    if (kind == QStringLiteral("RayTracingPipeline"))
    {
        return PassQueue::RayTracing;
    }
    return PassQueue::None;
}

PassQueue GetHeavierQueue(PassQueue first, PassQueue second)
{
    return static_cast<uint8>(first) >= static_cast<uint8>(second) ? first : second;
}

/// The heaviest pass queue inside a Subgraph node's configuration, following nested subgraphs. inoutCache holds one
/// answer per asset and configuration for one rebuild, so shared subgraphs are read once and a cycle ends.
PassQueue FindSubgraphQueue(const RenderGraphDocument& document,
                            const QJsonObject& node,
                            int32 depth,
                            QHash<QString, PassQueue>& inoutCache)
{
    const QString asset = node.value(QStringLiteral("asset")).toString();
    const QString configuration = node.value(QStringLiteral("configuration")).toString();
    const QString key = asset + QLatin1Char('#') + configuration;
    if (const QHash<QString, PassQueue>::const_iterator found = inoutCache.constFind(key); found != inoutCache.cend())
    {
        return found.value();
    }
    inoutCache.insert(key, PassQueue::None);
    QJsonObject graph;
    if (depth >= MAXIMUM_SUBGRAPH_QUEUE_DEPTH || document.GetGraph(asset, graph) == false)
    {
        return PassQueue::None;
    }
    PassQueue queue = PassQueue::None;
    for (const QJsonValueConstRef value :
         FindConfiguration(graph, configuration).value(QStringLiteral("nodes")).toArray())
    {
        const QJsonObject inner = value.toObject();
        const QString kind = inner.value(QStringLiteral("kind")).toString();
        queue = GetHeavierQueue(queue,
                                kind == QStringLiteral("Subgraph")
                                    ? FindSubgraphQueue(document, inner, depth + 1, inoutCache)
                                    : GetPassQueue(kind));
    }
    inoutCache.insert(key, queue);
    return queue;
}

QColor GetQueueColour(PassQueue queue)
{
    switch (queue)
    {
        case PassQueue::Raster:
            return GetCanvasColour(design::ThemeColour::GraphRaster);
        case PassQueue::Compute:
            return GetCanvasColour(design::ThemeColour::GraphCompute);
        case PassQueue::RayTracing:
            return GetCanvasColour(design::ThemeColour::GraphRayTracing);
        case PassQueue::None:
            break;
    }
    return {};
}

QString DescribeQueue(PassQueue queue)
{
    switch (queue)
    {
        case PassQueue::Raster:
            return QStringLiteral("raster");
        case PassQueue::Compute:
            return QStringLiteral("compute");
        case PassQueue::RayTracing:
            return QStringLiteral("ray tracing");
        case PassQueue::None:
            break;
    }
    return {};
}

/// One swatch of the card colour legend, at the toolbar icon size and sharp on high-density displays.
QPixmap MakeSwatch(const QColor& colour, int32 side, float64 devicePixelRatio)
{
    QPixmap swatch(QSize(side, side) * devicePixelRatio);
    swatch.setDevicePixelRatio(devicePixelRatio);
    swatch.fill(Qt::transparent);
    QPainter painter(&swatch);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setPen(Qt::NoPen);
    painter.setBrush(colour);
    painter.drawRoundedRect(QRectF(0, 0, side, side), design::RADIUS_CONTROL, design::RADIUS_CONTROL);
    return swatch;
}

/// One row of the card colour legend.
struct LegendEntry final
{
    QColor Colour;
    const char* Meaning;
};

/// Toolbar button whose menu names what each card header colour means, so the mapping is never a guess.
QToolButton* MakeColourLegend(QToolBar& inoutToolbar)
{
    // Drawn before the toolbar knows its screen, so at least at Retina density; Qt scales it down elsewhere.
    const float64 devicePixelRatio = math::Max(MINIMUM_SWATCH_PIXEL_RATIO, inoutToolbar.devicePixelRatioF());
    // The icon is four of the colours it explains, in a two by two grid.
    QPixmap icon(QSize(EDITOR_ICON_SIZE, EDITOR_ICON_SIZE) * devicePixelRatio);
    icon.setDevicePixelRatio(devicePixelRatio);
    icon.fill(Qt::transparent);
    {
        QPainter painter(&icon);
        painter.setRenderHint(QPainter::Antialiasing);
        painter.setPen(Qt::NoPen);
        const float64 cell = static_cast<float64>(EDITOR_ICON_SIZE - design::SPACING_EXTRA_SMALL) / 2;
        const QColor colours[] = {GetQueueColour(PassQueue::RayTracing),
                                  GetQueueColour(PassQueue::Compute),
                                  GetQueueColour(PassQueue::Raster),
                                  GetDomainColor(RenderGraphDomain::SceneView)};
        for (int32 index = 0; index < static_cast<int32>(std::size(colours)); ++index)
        {
            painter.setBrush(colours[index]);
            painter.drawRoundedRect(QRectF((index % 2) * (cell + design::SPACING_EXTRA_SMALL),
                                           (index / 2) * (cell + design::SPACING_EXTRA_SMALL),
                                           cell,
                                           cell),
                                    design::RADIUS_CONTROL,
                                    design::RADIUS_CONTROL);
        }
    }
    QToolButton* button = new QToolButton(&inoutToolbar);
    button->setObjectName(QStringLiteral("renderGraphColourLegend"));
    button->setAccessibleName(QStringLiteral("Card colours"));
    button->setToolTip(QStringLiteral("What the card colours mean"));
    button->setIcon(QIcon(icon));
    button->setToolButtonStyle(Qt::ToolButtonIconOnly);
    button->setPopupMode(QToolButton::InstantPopup);
    QMenu* menu = new QMenu(button);
    menu->setObjectName(QStringLiteral("renderGraphColourLegendMenu"));
    QWidget* panel = new QWidget(menu);
    panel->setObjectName(QStringLiteral("renderGraphColourLegendPanel"));
    QGridLayout* grid = new QGridLayout(panel);
    grid->setContentsMargins(design::SPACING_MEDIUM,
                             design::SPACING_SMALL,
                             design::SPACING_MEDIUM,
                             design::SPACING_SMALL);
    grid->setHorizontalSpacing(design::SPACING_SMALL);
    grid->setVerticalSpacing(design::SPACING_EXTRA_SMALL);
    const LegendEntry entries[] = {
        {GetQueueColour(PassQueue::RayTracing), "Ray tracing pass"},
        {GetQueueColour(PassQueue::Compute), "Compute pass"},
        {GetQueueColour(PassQueue::Raster), "Raster pass"},
        {GetDomainColor(RenderGraphDomain::Execution), "Other processing: tone map, accumulate, denoise"},
        {GetDomainColor(RenderGraphDomain::SceneView), "Scene and camera"},
        {GetDomainColor(RenderGraphDomain::Resource), "Resource: target, buffer, size, export"},
        {GetDomainColor(RenderGraphDomain::Subgraph), "Subgraph with no passes"},
        {GetDomainColor(RenderGraphDomain::Interface), "Configuration inputs and outputs, or unavailable here"},
    };
    const int32 swatchSide = panel->fontMetrics().height();
    int32 row = 0;
    for (const LegendEntry& entry : entries)
    {
        QLabel* swatch = new QLabel(panel);
        swatch->setPixmap(MakeSwatch(entry.Colour, swatchSide, devicePixelRatio));
        grid->addWidget(swatch, row, 0);
        QLabel* meaning = new QLabel(QString::fromUtf8(entry.Meaning), panel);
        meaning->setObjectName(QStringLiteral("renderGraphColourLegendEntry"));
        grid->addWidget(meaning, row, 1);
        ++row;
    }
    QLabel* note = new QLabel(QStringLiteral("A subgraph shows the heaviest work inside it."), panel);
    note->setObjectName(QStringLiteral("renderGraphColourLegendNote"));
    note->setForegroundRole(QPalette::PlaceholderText);
    grid->addWidget(note, row, 0, 1, 2);
    QWidgetAction* content = new QWidgetAction(menu);
    content->setDefaultWidget(panel);
    menu->addAction(content);
    button->setMenu(menu);
    return button;
}

QString DescribeDomain(RenderGraphDomain domain)
{
    switch (domain)
    {
        case RenderGraphDomain::SceneView:
            return QStringLiteral("scene/view");
        case RenderGraphDomain::Execution:
            return QStringLiteral("execution");
        case RenderGraphDomain::Resource:
            return QStringLiteral("resource");
        case RenderGraphDomain::Subgraph:
            return QStringLiteral("subgraph");
        case RenderGraphDomain::Interface:
            return QStringLiteral("interface");
    }
    return {};
}

QPainterPath MakeCurve(QPointF from, QPointF to)
{
    // Keep forward control points ordered across short gaps; backward links retain their routing.
    const float64 horizontalGap = to.x() - from.x();
    const float64 curveOffset =
        horizontalGap >= 0 ? math::Min(horizontalGap * 0.5,
                                       math::Clamp(horizontalGap * CURVE_GAP_SHARE, CURVE_OFFSET, MAXIMUM_CURVE_OFFSET))
                           : CURVE_OFFSET;
    QPainterPath path(from);
    path.cubicTo(from + QPointF(curveOffset, 0), to - QPointF(curveOffset, 0), to);
    return path;
}

int32 ClampCoordinate(float64 value)
{
    const float64 rounded = std::round(value);
    if (rounded > RenderGraphCanvas::MAX_COORDINATE)
    {
        return RenderGraphCanvas::MAX_COORDINATE;
    }
    if (rounded < -RenderGraphCanvas::MAX_COORDINATE)
    {
        return -RenderGraphCanvas::MAX_COORDINATE;
    }
    return static_cast<int32>(rounded);
}
} // namespace

RenderGraphDomain GetRenderGraphDomain(const QString& kind)
{
    if (kind == QStringLiteral("Scene") || kind == QStringLiteral("Camera"))
    {
        return RenderGraphDomain::SceneView;
    }
    if (kind == QStringLiteral("Buffer") || kind == QStringLiteral("StructuredBuffer") ||
        kind == QStringLiteral("Target") || kind == QStringLiteral("Export") || kind == QStringLiteral("RenderSize") ||
        kind == QStringLiteral("OutputSize"))
    {
        return RenderGraphDomain::Resource;
    }
    if (kind == QStringLiteral("Subgraph"))
    {
        return RenderGraphDomain::Subgraph;
    }
    return RenderGraphDomain::Execution;
}

bool CanDisableRenderGraphNode(const QString& kind)
{
    return GetRenderGraphDomain(kind) != RenderGraphDomain::Execution || IsPipelineNode(kind) == true ||
           kind == QStringLiteral("Raster") || kind == QStringLiteral("Present") || kind == QStringLiteral("Upscale") ||
           kind == QStringLiteral("Accumulate") || kind == QStringLiteral("Denoise") ||
           kind == QStringLiteral("ToneMap") || kind == QStringLiteral("Antialias") || kind == QStringLiteral("Switch");
}

QString DescribeDisabledNode(const QString& kind)
{
    if (kind == QStringLiteral("Export") || kind == QStringLiteral("Present"))
    {
        return QStringLiteral(
            "When disabled, this node creates no root. Keep a rendered route for each active camera.");
    }
    if (kind == QStringLiteral("Accumulate") || kind == QStringLiteral("ToneMap") ||
        kind == QStringLiteral("Antialias") || kind == QStringLiteral("Denoise") || kind == QStringLiteral("Upscale"))
    {
        return QStringLiteral("When disabled, this node forwards the original color input without processing it.");
    }
    if (kind == QStringLiteral("Subgraph"))
    {
        return QStringLiteral("Disabling skips all nested passes. A used output needs a matching input with "
                              "initialized data. Use a Switch to compare color outputs without rewiring.");
    }
    if (IsPipelineNode(kind) == true || kind == QStringLiteral("Raster"))
    {
        return QStringLiteral("Disabling skips the pass. Each used output needs initialized data on its paired input. "
                              "Otherwise reconnect its consumers to another producer.");
    }
    return QStringLiteral("Disabling skips this node. Reconnect consumers that need its output or enable it again.");
}

bool IsRenderGraphNodeEnabled(const QJsonObject& node)
{
    return CanDisableRenderGraphNode(node.value(QStringLiteral("kind")).toString()) == false ||
           node.value(QStringLiteral("enabled")) != QJsonValue(false);
}

namespace
{
/// CheckRenderGraphLink against one configuration record, which may hold a node that is not in the draft yet.
/// A nonnull addedSinkInputOrNull is checked as one more input of the sink node, for an input that does not exist yet
/// because it is declared elsewhere (a Subgraph's referenced configuration).
// Configuration and endpoints are distinct named identities.
// NOLINTBEGIN(bugprone-easily-swappable-parameters)
RenderGraphLinkCheck CheckLinkInRecord(const RenderGraphDocument& document,
                                       const QJsonObject& record,
                                       const QString& configuration,
                                       const QString& from,
                                       const QString& to,
                                       bool shouldReplaceExisting,
                                       const RenderGraphPort* addedSinkInputOrNull = nullptr)
// NOLINTEND(bugprone-easily-swappable-parameters)
{
    const QString source = GetEndpointNode(from);
    const QString sink = GetEndpointNode(to);
    if (from.count(QLatin1Char('.')) != 1 || to.count(QLatin1Char('.')) != 1)
    {
        return {QStringLiteral("Schema"), QStringLiteral("endpoints must be node.port")};
    }
    // Resolve the producing output: configuration inputs appear as `input.port` sources.
    QString sourceType;
    if (source == GetInputNode())
    {
        sourceType = FindType(ReadRenderGraphInterfacePorts(record.value(QStringLiteral("inputs")).toArray()),
                              GetEndpointPort(from));
    }
    else
    {
        RenderGraphNodePorts ports;
        const QJsonObject node = FindNode(record, source);
        if (node.isEmpty() == false && GetRenderGraphNodePorts(document, node, ports) == true)
        {
            sourceType = FindType(ports.Outputs, GetEndpointPort(from));
            if (sourceType.isEmpty() == true && FindType(ports.Inputs, GetEndpointPort(from)).isEmpty() == false)
            {
                return {QStringLiteral("Port"),
                        QStringLiteral("%1 is an input; drag a link from an output to an input").arg(from)};
            }
        }
    }
    if (sourceType.isEmpty() == true)
    {
        return {QStringLiteral("Port"), QStringLiteral("unknown output %1").arg(from)};
    }
    if (sink == GetOutputsNode())
    {
        const QJsonArray outputs = record.value(QStringLiteral("outputs")).toArray();
        const QString sinkType = FindType(ReadRenderGraphInterfacePorts(outputs), GetEndpointPort(to));
        if (sinkType.isEmpty() == true)
        {
            return {QStringLiteral("Port"), QStringLiteral("unknown configuration output %1").arg(to)};
        }
        if (sinkType != sourceType)
        {
            return {QStringLiteral("TypeMismatch"),
                    QStringLiteral("%1 (%2) cannot connect to %3 (%4)").arg(from, sourceType, to, sinkType)};
        }
        for (const QJsonValueConstRef value : outputs)
        {
            const QJsonObject output = value.toObject();
            if (output.value(QStringLiteral("id")).toString() == GetEndpointPort(to) &&
                output.value(QStringLiteral("source")).toString().isEmpty() == false && shouldReplaceExisting == false)
            {
                return {QStringLiteral("MultipleWriters"),
                        QStringLiteral("Configuration output %1 is connected; disconnect it first.").arg(to)};
            }
        }
        return {};
    }
    RenderGraphNodePorts sinkPorts;
    const QJsonObject sinkNode = FindNode(record, sink);
    if (sinkNode.isEmpty() == true || GetRenderGraphNodePorts(document, sinkNode, sinkPorts) == false)
    {
        return {QStringLiteral("Port"), QStringLiteral("unknown input %1").arg(to)};
    }
    if (addedSinkInputOrNull != nullptr)
    {
        if (FindType(sinkPorts.Inputs, addedSinkInputOrNull->Id).isEmpty() == false ||
            FindType(sinkPorts.Outputs, addedSinkInputOrNull->Id).isEmpty() == false)
        {
            return {QStringLiteral("Port"),
                    QStringLiteral("%1 already has a port named %2").arg(sink, addedSinkInputOrNull->Id)};
        }
        sinkPorts.Inputs.append(*addedSinkInputOrNull);
    }
    const QString sinkType = FindType(sinkPorts.Inputs, GetEndpointPort(to));
    if (sinkType.isEmpty() == true)
    {
        if (FindType(sinkPorts.Outputs, GetEndpointPort(to)).isEmpty() == false)
        {
            return {QStringLiteral("Port"), QStringLiteral("%1 is an output; links end at an input").arg(to)};
        }
        return {QStringLiteral("Port"), QStringLiteral("unknown input %1").arg(to)};
    }
    const QJsonArray edges = record.value(QStringLiteral("edges")).toArray();
    for (const QJsonValueConstRef edge : edges)
    {
        if (edge.toObject().value(QStringLiteral("to")).toString() == to && shouldReplaceExisting == false)
        {
            return {QStringLiteral("MultipleWriters"),
                    QStringLiteral("input %1 already has a connection from %2; disconnect it first")
                        .arg(to, edge.toObject().value(QStringLiteral("from")).toString())};
        }
    }
    if (sourceType != sinkType &&
        (sinkType != QStringLiteral("Texture") ||
         (sourceType != QStringLiteral("ColorTexture") && sourceType != QStringLiteral("DepthTexture"))))
    {
        return {QStringLiteral("TypeMismatch"),
                QStringLiteral("%1 (%2) cannot connect to %3 (%4)").arg(from, sourceType, to, sinkType)};
    }
    for (const RenderGraphPort& port : sinkPorts.Inputs)
    {
        if (port.Type != QStringLiteral("Scene"))
        {
            continue;
        }
        const QString bundle = sink + QLatin1Char('.') + port.Id;
        const QString memberPrefix = bundle + QLatin1Char('_');
        for (const QJsonValueConstRef value : edges)
        {
            const QString target = value.toObject().value(QStringLiteral("to")).toString();
            if ((to == bundle && target.startsWith(memberPrefix) == true) ||
                (to.startsWith(memberPrefix) == true && target == bundle))
            {
                return {QStringLiteral("MultipleWriters"),
                        QStringLiteral("Expand the Scene bundle before connecting its members; disconnect the member "
                                       "wires before reconnecting the full bundle.")};
            }
        }
    }
    // The new edge makes `sink` depend on `source`; a path sink -> ... -> source closes a cycle.
    QStringList pending{sink};
    QSet<QString> visited;
    for (int32 step = 0; pending.isEmpty() == false && step < MAX_CYCLE_SEARCH_STEPS; ++step)
    {
        const QString current = pending.takeFirst();
        if (current == source)
        {
            return {QStringLiteral("Cycle"),
                    QStringLiteral("connecting %1 to %2 would create a within-frame dependency cycle").arg(from, to)};
        }
        if (visited.contains(current) == true)
        {
            continue;
        }
        visited.insert(current);
        for (const QJsonValueConstRef edge : edges)
        {
            if (GetEndpointNode(edge.toObject().value(QStringLiteral("from")).toString()) == current)
            {
                pending.append(GetEndpointNode(edge.toObject().value(QStringLiteral("to")).toString()));
            }
        }
    }
    return CheckRenderGraphTextureContracts(document, record, configuration, from, to);
}

/// The displayed configuration record, or a failed check explaining why there is none.
// File and configuration are distinct named identities.
// NOLINTBEGIN(bugprone-easily-swappable-parameters)
RenderGraphLinkCheck ReadConfigurationRecord(const RenderGraphDocument& document,
                                             const QString& file,
                                             const QString& configuration,
                                             QJsonObject& outRecord)
// NOLINTEND(bugprone-easily-swappable-parameters)
{
    QJsonObject graph;
    if (document.GetGraph(file, graph) == false)
    {
        return {QStringLiteral("Schema"), QStringLiteral("the draft graph is not a JSON object")};
    }
    outRecord = FindConfiguration(graph, configuration);
    if (outRecord.isEmpty() == true)
    {
        return {QStringLiteral("Configuration"), QStringLiteral("configuration %1 is not declared").arg(configuration)};
    }
    return {};
}
} // namespace

// File, configuration and endpoints are distinct named identities.
// NOLINTBEGIN(bugprone-easily-swappable-parameters)
RenderGraphLinkCheck CheckRenderGraphLink(const RenderGraphDocument& document,
                                          const QString& file,
                                          const QString& configuration,
                                          const QString& from,
                                          const QString& to,
                                          bool shouldReplaceExisting)
// NOLINTEND(bugprone-easily-swappable-parameters)
{
    QJsonObject record;
    RenderGraphLinkCheck readCheck = ReadConfigurationRecord(document, file, configuration, record);
    if (readCheck.IsLegal() == false)
    {
        return readCheck;
    }
    return CheckLinkInRecord(document, record, configuration, from, to, shouldReplaceExisting);
}

// File, configuration and endpoints are distinct named identities.
// NOLINTBEGIN(bugprone-easily-swappable-parameters)
RenderGraphLinkCheck CheckRenderGraphLinkToNewNode(const RenderGraphDocument& document,
                                                   const QString& file,
                                                   const QString& configuration,
                                                   const QJsonObject& node,
                                                   const QString& from,
                                                   const QString& to)
// NOLINTEND(bugprone-easily-swappable-parameters)
{
    QJsonObject record;
    RenderGraphLinkCheck readCheck = ReadConfigurationRecord(document, file, configuration, record);
    if (readCheck.IsLegal() == false)
    {
        return readCheck;
    }
    const QString identity = node.value(QStringLiteral("id")).toString();
    if (identity.isEmpty() == true || identity == GetInputNode() || FindNode(record, identity).isEmpty() == false)
    {
        return {QStringLiteral("Port"), QStringLiteral("%1 is not a new node identity").arg(identity)};
    }
    if (GetEndpointNode(to) != identity)
    {
        return {QStringLiteral("Port"), QStringLiteral("%1 is not an input of the new node %2").arg(to, identity)};
    }
    QJsonArray nodes = record.value(QStringLiteral("nodes")).toArray();
    nodes.append(node);
    record.insert(QStringLiteral("nodes"), nodes);
    return CheckLinkInRecord(document, record, configuration, from, to, false);
}

// File, configuration and endpoints are distinct named identities.
// NOLINTBEGIN(bugprone-easily-swappable-parameters)
RenderGraphLinkCheck CheckRenderGraphLinkToNewInput(const RenderGraphDocument& document,
                                                    const QString& file,
                                                    const QString& configuration,
                                                    const QString& from,
                                                    const QString& to,
                                                    const QString& type)
// NOLINTEND(bugprone-easily-swappable-parameters)
{
    QJsonObject record;
    RenderGraphLinkCheck readCheck = ReadConfigurationRecord(document, file, configuration, record);
    if (readCheck.IsLegal() == false)
    {
        return readCheck;
    }
    const QString sink = GetEndpointNode(to);
    const QString port = GetEndpointPort(to);
    if (sink == GetOutputsNode())
    {
        QJsonArray outputs = record.value(QStringLiteral("outputs")).toArray();
        if (FindType(ReadRenderGraphInterfacePorts(outputs), port).isEmpty() == false)
        {
            return {QStringLiteral("Port"), QStringLiteral("configuration output %1 already exists").arg(port)};
        }
        outputs.append(QJsonObject{{QStringLiteral("id"), port},
                                   {QStringLiteral("type"), type},
                                   {QStringLiteral("source"), QString()},
                                   {QStringLiteral("required"), false}});
        record.insert(QStringLiteral("outputs"), outputs);
        return CheckLinkInRecord(document, record, configuration, from, to, false);
    }
    QJsonArray nodes = record.value(QStringLiteral("nodes")).toArray();
    for (qsizetype index = 0; index < nodes.size(); ++index)
    {
        QJsonObject node = nodes.at(index).toObject();
        if (node.value(QStringLiteral("id")).toString() != sink ||
            IsPipelineNode(node.value(QStringLiteral("kind")).toString()) == false)
        {
            continue;
        }
        // A pipeline declares its inputs in its own record, so the candidate record carries the new input and
        // the texture-contract inference sees it like any other.
        RenderGraphNodePorts ports;
        if (GetRenderGraphNodePorts(document, node, ports) == true &&
            (FindType(ports.Inputs, port).isEmpty() == false || FindType(ports.Outputs, port).isEmpty() == false))
        {
            return {QStringLiteral("Port"), QStringLiteral("%1 already has a port named %2").arg(sink, port)};
        }
        QJsonArray inputs = node.value(QStringLiteral("inputs")).toArray();
        inputs.append(QJsonObject{{QStringLiteral("id"), port},
                                  {QStringLiteral("type"), type},
                                  {QStringLiteral("required"), true}});
        node.insert(QStringLiteral("inputs"), inputs);
        nodes.replace(index, node);
        record.insert(QStringLiteral("nodes"), nodes);
        return CheckLinkInRecord(document, record, configuration, from, to, false);
    }
    const RenderGraphPort added{port, type};
    return CheckLinkInRecord(document, record, configuration, from, to, false, &added);
}

struct RenderGraphCanvas::NodeView final
{
    explicit NodeView(QGraphicsRectItem* frame) noexcept : Frame(frame) {}
    QString Id;
    QString Kind;
    RenderGraphDomain Domain = RenderGraphDomain::Execution;
    RenderGraphNodePorts Ports;
    /// Scene-owned frame item; nonnull for the view's lifetime (until the next Rebuild).
    QGraphicsRectItem* Frame;
    QHash<QString, QGraphicsEllipseItem*> InputItems;
    QHash<QString, QGraphicsEllipseItem*> OutputItems;
    QGraphicsSimpleTextItem* TitleLabelOrNull = nullptr;
    QString Title;
    /// Scene-owned header strip; its brush greys out when the node cannot run here.
    QGraphicsRectItem* HeaderOrNull = nullptr;
    QColor HeaderColour;
    /// "compute", "raster" or "ray tracing" when the header shows a pass queue; empty for other cards.
    QString QueueDescription;
    /// Badge below the card naming why the node cannot run here; hidden when it can.
    QGraphicsRectItem* AvailabilityBadgeOrNull = nullptr;
    QGraphicsSimpleTextItem* AvailabilityLabelOrNull = nullptr;
    QString AvailabilityText;
    bool IsUnavailable = false;
    /// Badge below the card naming the render scripts bound to the node; hidden without one.
    QGraphicsRectItem* ScriptBadgeOrNull = nullptr;
    QGraphicsSimpleTextItem* ScriptLabelOrNull = nullptr;
    QHash<QString, QGraphicsSimpleTextItem*> InputLabels;
    QHash<QString, QGraphicsSimpleTextItem*> OutputLabels;
    QGraphicsSimpleTextItem* ActivityLabelOrNull = nullptr;
    QGraphicsSimpleTextItem* SizeLabelOrNull = nullptr;
    QString ActivityText;
    QString CompactActivityText;
    QString SizeText;
    QGraphicsRectItem* PlanBadgeOrNull = nullptr;
    QGraphicsSimpleTextItem* PlanLabelOrNull = nullptr;
    QString PlanText;
    float64 PlanOpacity = 1;
    bool HasPlanActivity = false;
    float64 ActivityOpacity = 1;
    bool IsMovable = true;

    /// Dims the card for its state (inactive, disabled, pruned from the plan) and for a trace that does not pass
    /// through it. The state only fades the card's fill and header: its text ignores that and keeps full strength, so
    /// a dimmed card is still readable. The trace fades everything, since a card off the traced path is background.
    void SetOpacity(float64 stateOpacity, float64 traceOpacity)
    {
        Frame->setOpacity(stateOpacity * traceOpacity);
        const auto setLabelOpacity = [traceOpacity](QGraphicsSimpleTextItem* labelOrNull) {
            if (labelOrNull != nullptr)
            {
                labelOrNull->setFlag(QGraphicsItem::ItemIgnoresParentOpacity);
                labelOrNull->setOpacity(traceOpacity);
            }
        };
        setLabelOpacity(TitleLabelOrNull);
        setLabelOpacity(ActivityLabelOrNull);
        setLabelOpacity(SizeLabelOrNull);
        for (QGraphicsSimpleTextItem* labelOrNull : std::as_const(InputLabels))
        {
            setLabelOpacity(labelOrNull);
        }
        for (QGraphicsSimpleTextItem* labelOrNull : std::as_const(OutputLabels))
        {
            setLabelOpacity(labelOrNull);
        }
    }
};

namespace
{
/// Authored or interface connection before its scene item exists.
struct CanvasLink final
{
    QString From;
    QString To;
    bool IsEditable = true;
};
} // namespace

struct RenderGraphCanvas::EdgeView final
{
    EdgeView(const CanvasLink& link, QGraphicsPathItem* path)
        : From(link.From), To(link.To), Path(path), IsEditable(link.IsEditable)
    {
    }
    QString From;
    QString To;
    /// Scene-owned path item; nonnull for the view's lifetime (until the next Rebuild).
    QGraphicsPathItem* Path;
    bool IsEditable = true;
    /// Horizontal distance between its ports, set when the wire is laid out; a backward link counts as long.
    float64 Span = 0;
};

RenderGraphCanvas::RenderGraphCanvas(const RenderGraphDocument& document, QWidget* parentOrNull)
    : QGraphicsView(parentOrNull), mDocument(document), mScene(new QGraphicsScene(this)),
      mFramingToolbar(new QToolBar(this)), mFitGraphAction(new QAction(QStringLiteral("Fit Graph"), this)),
      mFitSelectionAction(new QAction(QStringLiteral("Fit Selection"), this)),
      mAutoLayoutAction(new QAction(QStringLiteral("Auto Layout"), this)),
      mMinimapAction(new QAction(QStringLiteral("Minimap"), this)), mZoomLabel(new QLabel(this)),
      mAvailabilityNotice(new QLabel(viewport())), mStageBar(new RenderGraphStageBar(viewport())),
      mNavigationNotice(new QLabel(viewport())), mTidyNotice(new QFrame(viewport())),
      mTidyNoticeText(new QLabel(mTidyNotice)), mSelectionBox(new QRubberBand(QRubberBand::Rectangle, viewport()))
{
    setObjectName(QStringLiteral("renderGraphCanvas"));
    setAccessibleName(QStringLiteral("Render graph canvas"));
    setScene(mScene);
    setRenderHint(QPainter::Antialiasing);
    setDragMode(QGraphicsView::NoDrag);
    setMouseTracking(true);
    setTransformationAnchor(QGraphicsView::NoAnchor);
    setResizeAnchor(QGraphicsView::AnchorViewCenter);
    setBackgroundBrush(GetCanvasColour(design::ThemeColour::SurfaceViewport));
    mFramingToolbar->setObjectName(QStringLiteral("renderGraphFramingToolbar"));
    mFramingToolbar->setAccessibleName(QStringLiteral("Canvas framing"));
    mFramingToolbar->setMovable(false);
    mFramingToolbar->setFloatable(false);
    mFramingToolbar->setToolButtonStyle(Qt::ToolButtonTextOnly);
    mFitGraphAction->setObjectName(QStringLiteral("renderGraphFitGraph"));
    mFitSelectionAction->setObjectName(QStringLiteral("renderGraphFitSelection"));
    mFitGraphAction->setShortcut(QKeySequence(Qt::Key_Home));
    mFitSelectionAction->setShortcut(QKeySequence(Qt::Key_F));
    QAction* resetZoom = new QAction(QStringLiteral("100%"), this);
    resetZoom->setObjectName(QStringLiteral("renderGraphResetZoom"));
    resetZoom->setShortcut(QKeySequence(QStringLiteral("Ctrl+0")));
    mFitGraphAction->setToolTip(QStringLiteral("Frame all nodes (Home)"));
    mFitSelectionAction->setToolTip(QStringLiteral("Frame selected nodes (F)"));
    resetZoom->setToolTip(
        QStringLiteral("Restore 100% zoom (%1)").arg(resetZoom->shortcut().toString(QKeySequence::NativeText)));
    mAutoLayoutAction->setObjectName(QStringLiteral("renderGraphAutoLayout"));
    mAutoLayoutAction->setShortcut(QKeySequence(QStringLiteral("Ctrl+Shift+L")));
    mAutoLayoutAction->setToolTip(QStringLiteral("Lay the cards out left to right by dependency order, with few "
                                                 "crossings: the selection if two or more are selected, otherwise "
                                                 "every card (%1). One undo step.")
                                      .arg(mAutoLayoutAction->shortcut().toString(QKeySequence::NativeText)));
    mMinimapAction->setObjectName(QStringLiteral("renderGraphToggleMinimap"));
    mMinimapAction->setCheckable(true);
    mMinimapAction->setChecked(true);
    mMinimapAction->setShortcut(QKeySequence(Qt::Key_M));
    mMinimapAction->setToolTip(QStringLiteral("Show or hide the minimap, an overview of the whole graph (M)"));
    mAutoLayoutAction->setIcon(GetEditorIcon(EditorIcon::AutoLayout));
    mMinimapAction->setIcon(GetEditorIcon(EditorIcon::Minimap));
    mFitGraphAction->setIcon(GetEditorIcon(EditorIcon::FrameAll));
    for (QAction* action : {mFitGraphAction, mFitSelectionAction, resetZoom, mAutoLayoutAction, mMinimapAction})
    {
        action->setShortcutContext(Qt::WidgetWithChildrenShortcut);
        addAction(action);
    }
    // View group: one Fit button (its menu holds the other framing commands) beside the zoom it changes, so three
    // framing buttons and a label read as one control. Every command keeps its own shortcut on the canvas.
    QMenu* framingMenu = new QMenu(this);
    framingMenu->setObjectName(QStringLiteral("renderGraphFramingMenu"));
    framingMenu->addAction(mFitGraphAction);
    framingMenu->addAction(mFitSelectionAction);
    framingMenu->addAction(resetZoom);
    QToolButton* fit = new QToolButton(mFramingToolbar);
    fit->setObjectName(QStringLiteral("renderGraphFit"));
    // Tool buttons show the icon text; the menu and the shortcut list keep the full "Fit Graph".
    mFitGraphAction->setIconText(QStringLiteral("Fit"));
    fit->setDefaultAction(mFitGraphAction);
    fit->setMenu(framingMenu);
    fit->setPopupMode(QToolButton::MenuButtonPopup);
    fit->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    fit->setAccessibleName(QStringLiteral("Fit graph and zoom"));
    mFramingToolbar->addWidget(fit);
    mZoomLabel->setObjectName(QStringLiteral("renderGraphZoomLabel"));
    mZoomLabel->setAccessibleName(QStringLiteral("Canvas zoom"));
    mZoomLabel->setMinimumWidth(mZoomLabel->fontMetrics().horizontalAdvance(QStringLiteral("8888%")));
    mFramingToolbar->addWidget(mZoomLabel);
    mFramingToolbar->addSeparator();
    // Layout group: Auto Layout leads with its label; the minimap toggle is a familiar icon with a tooltip.
    mFramingToolbar->addAction(mAutoLayoutAction);
    mFramingToolbar->addAction(mMinimapAction);
    if (QToolButton* layoutButtonOrNull =
            qobject_cast<QToolButton*>(mFramingToolbar->widgetForAction(mAutoLayoutAction));
        layoutButtonOrNull != nullptr)
    {
        layoutButtonOrNull->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    }
    if (QToolButton* minimapButtonOrNull = qobject_cast<QToolButton*>(mFramingToolbar->widgetForAction(mMinimapAction));
        minimapButtonOrNull != nullptr)
    {
        minimapButtonOrNull->setToolButtonStyle(Qt::ToolButtonIconOnly);
    }
    mFramingToolbar->addWidget(MakeColourLegend(*mFramingToolbar));
    mAvailabilityNotice->setObjectName(QStringLiteral("renderGraphAvailabilityNotice"));
    mAvailabilityNotice->setAccessibleName(QStringLiteral("Render graph availability"));
    mAvailabilityNotice->setWordWrap(true);
    mAvailabilityNotice->setTextFormat(Qt::PlainText);
    mAvailabilityNotice->setAutoFillBackground(true);
    mAvailabilityNotice->setMargin(design::SPACING_SMALL);
    {
        QPalette palette = mAvailabilityNotice->palette();
        palette.setColor(QPalette::Window, GetNodeBackground());
        palette.setColor(QPalette::WindowText, GetWarningColour());
        mAvailabilityNotice->setPalette(palette);
    }
    mAvailabilityNotice->hide();
    {
        QPalette palette = mStageBar->palette();
        palette.setColor(QPalette::Window, GetNodeBackground());
        mStageBar->setPalette(palette);
        connect(
            mStageBar,
            &RenderGraphStageBar::StageRequested,
            this,
            [this](const QString& node, const QString& slot) { static_cast<void>(RequestShaderStage(node, slot)); });
        mNavigationNotice->setObjectName(QStringLiteral("renderGraphNavigationNotice"));
        mNavigationNotice->setAccessibleName(QStringLiteral("Canvas problem"));
        mNavigationNotice->setWordWrap(true);
        mNavigationNotice->setTextFormat(Qt::PlainText);
        mNavigationNotice->setTextInteractionFlags(Qt::TextSelectableByMouse);
        mNavigationNotice->setAutoFillBackground(true);
        mNavigationNotice->setMargin(design::SPACING_SMALL);
        QPalette noticePalette = mNavigationNotice->palette();
        noticePalette.setColor(QPalette::Window, GetNodeBackground());
        noticePalette.setColor(QPalette::WindowText, GetWarningColour());
        mNavigationNotice->setPalette(noticePalette);
        mNavigationNotice->hide();
    }
    {
        mTidyNotice->setObjectName(QStringLiteral("renderGraphTidyNotice"));
        mTidyNotice->setAccessibleName(QStringLiteral("Tangled layout"));
        mTidyNotice->setFrameShape(QFrame::StyledPanel);
        mTidyNotice->setAutoFillBackground(true);
        QHBoxLayout* row = new QHBoxLayout(mTidyNotice);
        row->setContentsMargins(design::SPACING_SMALL,
                                design::SPACING_SMALL,
                                design::SPACING_SMALL,
                                design::SPACING_SMALL);
        row->setSpacing(design::SPACING_SMALL);
        mTidyNoticeText->setObjectName(QStringLiteral("renderGraphTidyNoticeText"));
        mTidyNoticeText->setTextFormat(Qt::PlainText);
        mTidyNoticeText->setWordWrap(true);
        row->addWidget(mTidyNoticeText, 1);
        QPushButton* tidy = new QPushButton(QStringLiteral("Tidy layout"), mTidyNotice);
        tidy->setObjectName(QStringLiteral("renderGraphTidyButton"));
        tidy->setProperty("visualRole", QStringLiteral("primary"));
        tidy->setToolTip(QStringLiteral("Lay every card out left to right by dependency order, as Auto Layout does. "
                                        "One undo step; saved positions change only when you press it."));
        row->addWidget(tidy);
        QPushButton* dismiss = new QPushButton(QStringLiteral("Keep my layout"), mTidyNotice);
        dismiss->setObjectName(QStringLiteral("renderGraphTidyDismiss"));
        dismiss->setToolTip(QStringLiteral("Hide this suggestion for this configuration until the editor restarts."));
        row->addWidget(dismiss);
        connect(tidy, &QPushButton::clicked, this, [this]() {
            static_cast<void>(ApplyLayout(RenderGraphLayoutOperation::Arrange, true));
        });
        connect(dismiss, &QPushButton::clicked, this, [this]() {
            mDismissedTidyLayouts.insert(mFile + QLatin1Char('#') + mConfiguration);
            mTidyNotice->hide();
        });
        mTidyNotice->hide();
    }
    connect(mFitGraphAction, &QAction::triggered, this, &RenderGraphCanvas::FitGraph);
    connect(mFitSelectionAction, &QAction::triggered, this, &RenderGraphCanvas::FitSelection);
    connect(mAutoLayoutAction, &QAction::triggered, this, [this]() { static_cast<void>(AutoLayout()); });
    connect(mMinimapAction, &QAction::toggled, this, &RenderGraphCanvas::SetMinimapVisible);
    connect(resetZoom, &QAction::triggered, this, &RenderGraphCanvas::ResetZoom);
    mNavigation = new RenderGraphNavigation(*mFramingToolbar, *this);
    mDiagnostics = new RenderGraphDiagnostics(mDocument, *mFramingToolbar, *this);
    mHistoryOrNull = new RenderGraphHistory(mDocument, *this);
    mMinimapOrNull = new RenderGraphMinimap(*this, viewport());
    connect(horizontalScrollBar(), &QScrollBar::valueChanged, mMinimapOrNull, qOverload<>(&QWidget::update));
    connect(verticalScrollBar(), &QScrollBar::valueChanged, mMinimapOrNull, qOverload<>(&QWidget::update));
    connect(mScene, &QGraphicsScene::changed, mMinimapOrNull, qOverload<>(&QWidget::update));
    mCommentsOrNull = new RenderGraphComments(*this, *mScene);
    mReroutesOrNull = new RenderGraphReroutes(*this);
    connect(mDiagnostics, &RenderGraphDiagnostics::Changed, mCommentsOrNull, &RenderGraphComments::RefreshCounts);
    connect(mReroutesOrNull, &RenderGraphReroutes::PreviewChanged, this, &RenderGraphCanvas::updateEdges);
    mExecutionPlanOrNull = new RenderGraphExecutionPlan(mDocument, *this, *mFramingToolbar);
    connect(mExecutionPlanOrNull, &RenderGraphExecutionPlan::Changed, this, &RenderGraphCanvas::RefreshPlanOverlay);
    connect(mHistoryOrNull, &RenderGraphHistory::Changed, this, &RenderGraphCanvas::RefreshPlanOverlay);
    setViewportMargins(0, mFramingToolbar->sizeHint().height() + mHistoryOrNull->sizeHint().height(), 0, 0);
    connect(mNavigation, &RenderGraphNavigation::TraceChanged, this, &RenderGraphCanvas::updateConnectionHighlight);
    connect(mNavigation, &RenderGraphNavigation::NodeRequested, this, [this](const QString& identity) {
        const NodeView* viewOrNull = mNodes.value(identity, nullptr);
        if (viewOrNull == nullptr || viewOrNull->IsMovable == false)
        {
            return;
        }
        mHoveredPort.clear();
        mHoveredNode.clear();
        mCommentsOrNull->RevealNode(identity);
        SelectNode(identity);
        notifySelection();
        Q_EMIT NodeSelected(identity);
        FitSelection();
    });
    updateFramingControls();
    updateSemanticZoom();
    setToolTip(QStringLiteral(
        "Left-drag empty space to box-select · Shift adds to selection · middle-drag or "
        "Space+left-drag pans (two-finger scroll on a touchpad) · Copy/Paste reuses node groups "
        "· drag nodes to arrange them (one "
        "undo step per drag) · drag from an output port to an "
        "input port to connect or replace · right-click nodes, wires or ports to edit · "
        "double-click a wire to add a reroute point · drag points to move them · "
        "Delete removes the selected point, node or link · double-click a "
        "Subgraph to enter it, or any other node to show details · pinch, wheel or Ctrl+scroll "
        "zooms around the pointer · "
        "Home or two-finger double-tap frames the graph · F frames selection · Ctrl/Command+0 resets zoom"));
}

RenderGraphCanvas::~RenderGraphCanvas()
{
    delete mExecutionPlanOrNull;
    delete mReroutesOrNull;
    delete mCommentsOrNull;
    qDeleteAll(mNodes);
    qDeleteAll(mEdges);
}

RenderGraphReroutes& RenderGraphCanvas::GetReroutes() noexcept
{
    return *mReroutesOrNull;
}
RenderGraphComments& RenderGraphCanvas::GetComments() noexcept
{
    return *mCommentsOrNull;
}
RenderGraphDiagnostics& RenderGraphCanvas::GetDiagnostics() noexcept
{
    return *mDiagnostics;
}
RenderGraphExecutionPlan& RenderGraphCanvas::GetExecutionPlan() noexcept
{
    return *mExecutionPlanOrNull;
}

void RenderGraphCanvas::RefreshPlanOverlay()
{
    for (NodeView* view : std::as_const(mNodes))
    {
        const RenderGraphPlanAnnotation annotation = mExecutionPlanOrNull->GetNodeAnnotation(view->Id);
        view->HasPlanActivity = view->IsMovable == true && annotation.HasActivity == true;
        view->PlanOpacity = annotation.IsPruned == true ? INACTIVE_OPACITY : 1;
        view->PlanText = annotation.Label;
        if (view->PlanBadgeOrNull != nullptr)
        {
            view->PlanBadgeOrNull->setToolTip(annotation.Explanation.toHtmlEscaped());
        }
    }
    mCommentsOrNull->RefreshCounts();
    updateConnectionHighlight();
    updateSemanticZoom(true);
}

uint64 RenderGraphCanvas::GetDocumentRevision() const noexcept
{
    return mDocument.GetRevision();
}
QVector<RenderGraphLayoutNode> RenderGraphCanvas::GetAuthoredNodeBounds() const
{
    QVector<RenderGraphLayoutNode> nodes;
    for (const NodeView* view : std::as_const(mNodes))
    {
        if (view->IsMovable == true)
        {
            nodes.append({view->Id, QRectF(view->Frame->pos(), view->Frame->rect().size())});
        }
    }
    return nodes;
}
void RenderGraphCanvas::PreviewNodePositions(const QVector<RenderGraphNodePosition>& positions)
{
    for (const RenderGraphNodePosition& position : positions)
    {
        NodeView* viewOrNull = mNodes.value(position.Node, nullptr);
        if (viewOrNull != nullptr && viewOrNull->IsMovable == true)
        {
            viewOrNull->Frame->setPos(ClampCoordinate(position.X), ClampCoordinate(position.Y));
        }
    }
    updateEdges();
}

void RenderGraphCanvas::ShowConfiguration(const QString& file, const QString& configuration)
{
    const bool isSame = file == mFile && configuration == mConfiguration;
    if (isSame == false && mFile.isEmpty() == false)
    {
        Q_EMIT ConfigurationLeaving(mFile, mConfiguration);
    }
    mHistoryOrNull->BeforeShow(file, configuration);
    if (isSame == false)
    {
        mCommentsOrNull->SetRevealedFrames({});
        mNavigation->SetTraceDirection(RenderGraphTraceDirection::None);
    }
    mFile = file;
    mConfiguration = configuration;
    const bool wasEmpty = mNodes.isEmpty();
    Rebuild();
    if (isSame == false || (wasEmpty == true && mNodes.isEmpty() == false))
    {
        // A different configuration starts with no selection and fits its contents.
        SelectNode({});
        mShouldFitOnShow = true;
        if (isVisible() == true)
        {
            FitGraph();
        }
    }
    mHistoryOrNull->AfterShow();
}

void RenderGraphCanvas::showEvent(QShowEvent* event)
{
    QGraphicsView::showEvent(event);
    // A new graph can be loaded while the empty-state page still hides this view.
    // Fit only that pending configuration after the splitter has laid out its viewport.
    QTimer::singleShot(0, this, [this]() {
        if (mShouldFitOnShow == true)
        {
            FitGraph();
        }
    });
}

void RenderGraphCanvas::resizeEvent(QResizeEvent* event)
{
    QGraphicsView::resizeEvent(event);
    if (mHistoryOrNull == nullptr)
    {
        return;
    }
    const int32 historyHeight = mHistoryOrNull->sizeHint().height();
    const int32 framingHeight = mFramingToolbar->sizeHint().height();
    const int32 height = historyHeight + framingHeight;
    if (viewportMargins().top() != height)
    {
        setViewportMargins(0, height, 0, 0);
    }
    const int32 toolbarWidth = width() - 2 * frameWidth();
    mHistoryOrNull->setGeometry(frameWidth(), frameWidth(), toolbarWidth, historyHeight);
    mFramingToolbar->setGeometry(frameWidth(), frameWidth() + historyHeight, toolbarWidth, framingHeight);
    placeMinimap();
    placeAvailabilityNotice();
    placeTidyNotice();
    placeStageBar();
}

void RenderGraphCanvas::placeMinimap()
{
    if (mMinimapOrNull == nullptr)
    {
        return;
    }
    // On a small canvas the full-size map covers much of the graph. Shrink it with the viewport, and
    // hide it when even the smaller map would still crowd the corner. The user's own choice (M) stays.
    const QSize full = mMinimapOrNull->sizeHint();
    const int32 viewportWidth = viewport()->width();
    const int32 viewportHeight = viewport()->height();
    const bool shouldShowMinimap = mMinimapAction->isChecked() == true && mNodes.isEmpty() == false;
    const bool isSmall = viewportHeight < full.height() * MINIMAP_SMALL_VIEWPORT_FACTOR ||
                         viewportWidth < full.width() * MINIMAP_SMALL_VIEWPORT_FACTOR;
    const bool isTooSmall = viewportHeight < full.height() * MINIMAP_HIDE_VIEWPORT_FACTOR ||
                            viewportWidth < full.width() * MINIMAP_HIDE_VIEWPORT_FACTOR;
    if (shouldShowMinimap == true)
    {
        mMinimapOrNull->setVisible(isTooSmall == false);
    }
    if (isSmall == true && isTooSmall == false)
    {
        mMinimapOrNull->setFixedSize(full.width() / 2, full.height() / 2);
    }
    else
    {
        mMinimapOrNull->setFixedSize(full);
    }
    mMinimapOrNull->move(viewport()->width() - mMinimapOrNull->width() - design::SPACING_MEDIUM,
                         viewport()->height() - mMinimapOrNull->height() - design::SPACING_MEDIUM);
    mMinimapOrNull->raise();
    if (mTidyNotice->isVisibleTo(this) == true && getMinimapReserve() != mTidyNoticeReserve)
    {
        placeTidyNotice();
    }
}

void RenderGraphCanvas::placeAvailabilityNotice()
{
    const int32 width = viewport()->width() - 2 * design::SPACING_MEDIUM;
    mAvailabilityNotice->setFixedWidth(math::Max(int32{0}, width));
    mAvailabilityNotice->adjustSize();
    mAvailabilityNotice->move(design::SPACING_MEDIUM, design::SPACING_MEDIUM);
    mAvailabilityNotice->raise();
}

int32 RenderGraphCanvas::getMinimapReserve() const
{
    const bool hasMinimap = mMinimapOrNull != nullptr && mMinimapOrNull->isVisibleTo(this) == true;
    return hasMinimap == true ? mMinimapOrNull->width() + design::SPACING_MEDIUM : 0;
}

void RenderGraphCanvas::placeTidyNotice()
{
    // The text wraps, so the notice (and its buttons) always fits the viewport beside the minimap's corner,
    // however narrow the dock.
    const int32 minimapReserve = getMinimapReserve();
    mTidyNoticeReserve = minimapReserve;
    mTidyNotice->setFixedWidth(
        qMin(TIDY_NOTICE_MAXIMUM_WIDTH,
             qMax(NOTICE_MINIMUM_WIDTH,
                  viewport()->width() - static_cast<int32>(2 * design::SPACING_MEDIUM) - minimapReserve)));
    // Wrapped text needs the height for this width; the plain size hint is for the unwrapped line.
    const int32 noticeWidth = mTidyNotice->width();
    mTidyNotice->resize(
        noticeWidth,
        qMax(mTidyNotice->sizeHint().height(), mTidyNotice->layout()->totalHeightForWidth(noticeWidth)));
    mTidyNotice->move(design::SPACING_MEDIUM, viewport()->height() - mTidyNotice->height() - design::SPACING_MEDIUM);
    mTidyNotice->raise();
}

void RenderGraphCanvas::refreshStageBar()
{
    const QStringList selection = GetSelectedNodes();
    const QString node = selection.size() == 1 ? selection.constFirst() : QString();
    const NodeView* viewOrNull = mNodes.value(node, nullptr);
    QList<RenderGraphNodeStage> stages;
    if (viewOrNull != nullptr && viewOrNull->IsMovable == true)
    {
        stages = ListRenderGraphNodeStages(mDocument, mFile, mConfiguration, node);
    }
    if (node != mStageBar->GetNode())
    {
        mNavigationNotice->clear();
        mNavigationNotice->hide();
    }
    mStageBar->SetStages(stages.isEmpty() == true ? QString() : node, stages);
    placeStageBar();
}

void RenderGraphCanvas::placeStageBar()
{
    const NodeView* viewOrNull = mNodes.value(mStageBar->GetNode(), nullptr);
    const bool shouldShow = viewOrNull != nullptr && mStageBar->GetStages().isEmpty() == false &&
                            mIsDragging == false && transform().m11() >= PORT_LABEL_VIEW_SCALE;
    mStageBar->setVisible(shouldShow);
    if (shouldShow == true)
    {
        mStageBar->adjustSize();
        const QPoint corner = mapFromScene(viewOrNull->Frame->scenePos());
        const int32 x = qBound(0, corner.x(), qMax(0, viewport()->width() - mStageBar->width()));
        const int32 above = corner.y() - mStageBar->height() - design::SPACING_SMALL;
        const int32 y = qBound(0, above, qMax(0, viewport()->height() - mStageBar->height()));
        mStageBar->move(x, y);
        mStageBar->raise();
    }
    if (mNavigationNotice->text().isEmpty() == false && shouldShow == false)
    {
        // Wrap beside the minimap's corner, which would otherwise cover the end of a long reason.
        const int32 available = qMax(0, viewport()->width() - static_cast<int32>(2 * design::SPACING_MEDIUM));
        mNavigationNotice->setFixedWidth(qMin(available, qMax(NOTICE_MINIMUM_WIDTH, available - getMinimapReserve())));
        mNavigationNotice->adjustSize();
        mNavigationNotice->move(design::SPACING_MEDIUM,
                                viewport()->height() - mNavigationNotice->height() -
                                    static_cast<int32>(design::SPACING_MEDIUM));
        mNavigationNotice->show();
        mNavigationNotice->raise();
    }
    else
    {
        mNavigationNotice->hide();
    }
}

RenderGraphStageBar& RenderGraphCanvas::GetStageBar() noexcept
{
    return *mStageBar;
}

bool RenderGraphCanvas::RequestShaderStage(const QString& node, const QString& slot)
{
    for (const RenderGraphNodeStage& stage : ListRenderGraphNodeStages(mDocument, mFile, mConfiguration, node))
    {
        if (stage.Slot == slot)
        {
            Q_EMIT ShaderStageRequested(node, slot);
            return true;
        }
    }
    return false;
}

void RenderGraphCanvas::ShowNavigationProblem(const QString& message)
{
    mStageBar->ShowMessage(message);
    mNavigationNotice->setText(message);
    placeStageBar();
}

QString RenderGraphCanvas::GetNavigationProblem() const
{
    return mNavigationNotice->text();
}

void RenderGraphCanvas::scrollContentsBy(int deltaX, int deltaY)
{
    QGraphicsView::scrollContentsBy(deltaX, deltaY);
    // Scrolling moves the viewport's child widgets too; keep the minimap in its corner before placing notices.
    placeMinimap();
    placeStageBar();
    if (mLinkPreviewOrNull != nullptr && mLinkPreviewOrNull->isVisible() == true)
    {
        // The scene moved under a held wire, so a release now would edit what is there instead.
        previewLinkAt(mLinkPointer);
    }
    if (mTidyNotice->isVisibleTo(this) == true)
    {
        mTidyNotice->move(design::SPACING_MEDIUM,
                          viewport()->height() - mTidyNotice->height() - design::SPACING_MEDIUM);
    }
}

void RenderGraphCanvas::SetDeviceProfile(const RenderGraphDeviceProfile& profile)
{
    mDeviceProfile = profile;
    refreshFeedback();
    Q_EMIT DeviceProfileChanged();
}

void RenderGraphCanvas::SetScriptNotes(const QMap<QString, RenderGraphScriptNote>& notes)
{
    if (notes == mScriptNotes)
    {
        return;
    }
    mScriptNotes = notes;
    refreshFeedback();
}

RenderGraphAvailabilityFeedback RenderGraphCanvas::GetNodeAvailability(const QString& node) const
{
    return mAvailability.Nodes.value(node);
}

RenderGraphMinimap& RenderGraphCanvas::GetMinimap() noexcept
{
    return *mMinimapOrNull;
}

void RenderGraphCanvas::SetMinimapVisible(bool isVisible)
{
    mMinimapAction->setChecked(isVisible);
    mMinimapOrNull->setVisible(isVisible == true && mNodes.isEmpty() == false);
    placeMinimap();
    placeTidyNotice();
}

bool RenderGraphCanvas::IsMinimapVisible() const noexcept
{
    return mMinimapAction->isChecked();
}

QVector<RenderGraphMinimapCard> RenderGraphCanvas::GetMinimapCards() const
{
    QVector<RenderGraphMinimapCard> cards;
    if (mCommentsOrNull != nullptr)
    {
        for (const QRectF& frame : mCommentsOrNull->GetFrameRectangles())
        {
            cards.append({ .Bounds = frame, .Colour = GetCanvasColour(design::ThemeColour::BorderControl) });
        }
    }
    const QStringList selected = GetSelectedNodes();
    for (const NodeView* view : std::as_const(mNodes))
    {
        if (view->Frame->isVisible() == true)
        {
            cards.append(
            {
                .Bounds = view->Frame->sceneBoundingRect(),
                .Colour = view->HeaderColour,
                .IsSelected = selected.contains(view->Id),
            });
        }
    }
    return cards;
}

QRectF RenderGraphCanvas::GetVisibleSceneRectangle() const
{
    return mapToScene(viewport()->rect()).boundingRect();
}

void RenderGraphCanvas::CentreViewOn(QPointF scenePosition)
{
    if (math::IsFinite(scenePosition.x()) == false || math::IsFinite(scenePosition.y()) == false)
    {
        return;
    }
    // Qt clamps scrolling to the scene rectangle; include the view around the target so it can be centred.
    const QSizeF half = GetVisibleSceneRectangle().size() * 0.5;
    mScene->setSceneRect(mScene->sceneRect().united(
        QRectF(scenePosition - QPointF(half.width(), half.height()), QSizeF(2 * half.width(), 2 * half.height()))));
    centerOn(scenePosition);
}

bool RenderGraphCanvas::AutoLayout()
{
    return ApplyLayout(RenderGraphLayoutOperation::Arrange, GetSelectedNodes().size() < 2);
}

void RenderGraphCanvas::paintEvent(QPaintEvent* event)
{
    // Also handles a transform applied by a host/test through QGraphicsView's API.
    updateSemanticZoom();
    QGraphicsView::paintEvent(event);
    placeMinimap();
    mMinimapOrNull->update();
}

void RenderGraphCanvas::FitGraph()
{
    QRectF bounds;
    for (const NodeView* view : std::as_const(mNodes))
    {
        if (view->Frame->isVisible() == true)
        {
            bounds = bounds.united(view->Frame->sceneBoundingRect());
        }
    }
    bounds = bounds.united(mCommentsOrNull->GetBounds()).united(mReroutesOrNull->GetBounds());
    fitBounds(bounds, true);
    mShouldFitOnShow = false;
}

void RenderGraphCanvas::FitSelection()
{
    QRectF bounds;
    for (const QString& identity : GetSelectedNodes())
    {
        const QString stage = mCommentsOrNull->GetCollapsedFrame(identity);
        bounds = bounds.united(stage.isEmpty() == true ? mNodes.value(identity)->Frame->sceneBoundingRect()
                                                       : mCommentsOrNull->GetFrameBounds(stage));
    }
    fitBounds(bounds);
}

void RenderGraphCanvas::fitBounds(const QRectF& bounds, bool shouldClearMinimap)
{
    if (bounds.isEmpty() == true || viewport()->width() <= 1 || viewport()->height() <= 1)
    {
        return;
    }
    const QRectF padded = bounds.adjusted(-FRAME_PADDING, -FRAME_PADDING, FRAME_PADDING, FRAME_PADDING);
    const auto getScale = [&padded](const QRectF& area) {
        return math::Min(area.width() / padded.width(), area.height() / padded.height());
    };
    const QRectF whole(viewport()->rect());
    QRectF available = whole;
    if (shouldClearMinimap == true && mMinimapAction->isChecked() == true && mNodes.isEmpty() == false)
    {
        // The minimap sits in the bottom-right corner. Give up either the band beside it or the band above it,
        // whichever costs less magnification; a graph that already leaves the corner empty loses nothing.
        const QSizeF map(mMinimapOrNull->size());
        const QRectF beside(whole.topLeft(),
                            QSizeF(whole.width() - map.width() - 2 * design::SPACING_MEDIUM, whole.height()));
        const QRectF above(whole.topLeft(),
                           QSizeF(whole.width(), whole.height() - map.height() - 2 * design::SPACING_MEDIUM));
        if (beside.width() > 0 && above.height() > 0)
        {
            available = getScale(beside) >= getScale(above) ? beside : above;
        }
    }
    const float64 target = math::Clamp(getScale(available), MINIMUM_VIEW_SCALE, MAXIMUM_VIEW_SCALE);
    // Centre the bounds in the available area: shift the view centre by the area's offset from the viewport's.
    const QPointF offset = (whole.center() - available.center()) / target;
    applyViewTransform(
    {
        .Selection = {},
        .CentreScene = bounds.center() + offset,
        .Zoom = target,
        .Trace = RenderGraphTraceDirection::None,
        .RevealedFrames = {},
    });
}

void RenderGraphCanvas::ResetZoom()
{
    const QPointF position = viewport()->rect().center();
    const QPointF before = viewportTransform().inverted().map(position);
    resetTransform();
    const QPointF after = viewportTransform().inverted().map(position);
    const QPointF offset = after - before;
    translate(offset.x(), offset.y());
    updateSemanticZoom();
}

RenderGraphViewState RenderGraphCanvas::CaptureViewState() const
{
    return
    {
        .Selection = GetSelectedNodes(),
        .CentreScene =
            viewportTransform().inverted().map(QPointF(viewport()->width() * 0.5, viewport()->height() * 0.5)),
        .Zoom = math::Clamp(transform().m11(), MINIMUM_VIEW_SCALE, MAXIMUM_VIEW_SCALE),
        .Trace = mNavigation->GetTraceDirection(),
        .RevealedFrames = mCommentsOrNull->GetRevealedFrames(),
    };
}

bool RenderGraphCanvas::RestoreViewState(const RenderGraphViewState& state)
{
    if (math::IsFinite(state.Zoom) == false || state.Zoom < MINIMUM_VIEW_SCALE || state.Zoom > MAXIMUM_VIEW_SCALE ||
        math::IsFinite(state.CentreScene.x()) == false || math::IsFinite(state.CentreScene.y()) == false ||
        math::Abs(state.CentreScene.x()) > MAX_RESTORED_CENTRE_COORDINATE ||
        math::Abs(state.CentreScene.y()) > MAX_RESTORED_CENTRE_COORDINATE ||
        (state.Trace != RenderGraphTraceDirection::None && state.Trace != RenderGraphTraceDirection::Upstream &&
         state.Trace != RenderGraphTraceDirection::Downstream))
    {
        return false;
    }
    mShouldFitOnShow = false;
    mHoveredPort.clear();
    mHoveredNode.clear();
    mCommentsOrNull->SetRevealedFrames(state.RevealedFrames);
    SelectNodes(state.Selection);
    mNavigation->SetTraceDirection(state.Trace);
    applyViewTransform(state);
    notifySelection();
    const QStringList selected = GetSelectedNodes();
    if (selected.isEmpty() == false)
    {
        Q_EMIT NodeSelected(selected.first());
    }
    return true;
}

void RenderGraphCanvas::applyViewTransform(const RenderGraphViewState& state)
{
    if (math::IsFinite(state.Zoom) == false || state.Zoom <= 0 || math::IsFinite(state.CentreScene.x()) == false ||
        math::IsFinite(state.CentreScene.y()) == false)
    {
        return;
    }
    // Qt clamps panning to the scene rectangle. Include the restored viewport so its centre
    // remains reachable even after a resize or a graph edit that shrinks the node bounds.
    const float64 halfWidthScene = static_cast<float64>(viewport()->width()) / state.Zoom / 2 + FRAME_PADDING;
    const float64 halfHeightScene = static_cast<float64>(viewport()->height()) / state.Zoom / 2 + FRAME_PADDING;
    const QRectF visibleScene(state.CentreScene.x() - halfWidthScene,
                              state.CentreScene.y() - halfHeightScene,
                              2 * halfWidthScene,
                              2 * halfHeightScene);
    mScene->setSceneRect(mScene->sceneRect().united(visibleScene));
    setTransform(QTransform::fromScale(state.Zoom, state.Zoom));
    centerOn(state.CentreScene);
    const QPointF centreScene =
        viewportTransform().inverted().map(QPointF(viewport()->width() * 0.5, viewport()->height() * 0.5));
    const QPointF offsetScene = centreScene - state.CentreScene;
    translate(offsetScene.x(), offsetScene.y());
    updateSemanticZoom();
}

RenderGraphHistory& RenderGraphCanvas::GetHistory() noexcept
{
    return *mHistoryOrNull;
}

void RenderGraphCanvas::updateFramingControls()
{
    mFitGraphAction->setEnabled(mNodes.isEmpty() == false);
    mFitSelectionAction->setEnabled(GetSelectedNodes().isEmpty() == false);
    mAutoLayoutAction->setEnabled(mFile.isEmpty() == false && mNodes.isEmpty() == false);
    mMinimapOrNull->setVisible(mMinimapAction->isChecked() == true && mNodes.isEmpty() == false);
    placeMinimap();
}

void RenderGraphCanvas::updateSemanticZoom(bool shouldForce)
{
    placeStageBar();
    const float64 viewScale = transform().m11();
    if (math::IsFinite(viewScale) == false || viewScale <= 0 || (shouldForce == false && viewScale == mPresentedScale))
    {
        return;
    }
    mPresentedScale = viewScale;
    mZoomLabel->setText(QStringLiteral("%1%").arg(viewScale * PERCENT_SCALE, 0, 'f', 0));
    const bool hasDetails = viewScale >= DETAIL_VIEW_SCALE;
    const bool hasPortLabels = viewScale >= PORT_LABEL_VIEW_SCALE;
    const bool hasReadableCards = NODE_WIDTH * viewScale >= MINIMUM_TEXT_CARD_WIDTH;
    const bool hasTitles = NODE_WIDTH * viewScale >= MINIMUM_TITLE_CARD_WIDTH;
    const bool isOverview = hasPortLabels == false;
    if (isOverview != mIsOverview)
    {
        mIsOverview = isOverview;
        updateConnectionHighlight();
    }
    mZoomLabel->setToolTip(hasDetails == true ? QStringLiteral("Detailed view: ports, activity and resource metadata")
                           : hasPortLabels == true ? QStringLiteral("Working view: ports and compact activity")
                                                   : QStringLiteral("Overview: node titles only; hover for details"));
    for (NodeView* view : std::as_const(mNodes))
    {
        if (view->PlanBadgeOrNull != nullptr && view->PlanLabelOrNull != nullptr)
        {
            view->PlanBadgeOrNull->setVisible(mExecutionPlanOrNull->IsEnabled() == true && view->IsMovable == true &&
                                              hasReadableCards == true);
            SetScaledLabel(*view->PlanLabelOrNull,
                           view->PlanText,
                           viewScale,
                           CanvasLabelRole::Annotation,
                           NODE_WIDTH - 2 * NODE_PADDING);
            const float64 badgeHeight =
                view->PlanLabelOrNull->boundingRect().height() * view->PlanLabelOrNull->scale() + NODE_PADDING;
            view->PlanBadgeOrNull->setRect(0, 0, NODE_WIDTH, badgeHeight);
            view->PlanBadgeOrNull->setPos(0, -badgeHeight - NODE_PADDING);
            view->PlanLabelOrNull->setPos(NODE_PADDING, NODE_PADDING / 2);
        }
        if (view->AvailabilityBadgeOrNull != nullptr && view->AvailabilityLabelOrNull != nullptr)
        {
            view->AvailabilityBadgeOrNull->setVisible(view->IsUnavailable == true && hasReadableCards == true);
            SetScaledLabel(*view->AvailabilityLabelOrNull,
                           view->AvailabilityText,
                           viewScale,
                           CanvasLabelRole::Annotation,
                           NODE_WIDTH - 2 * NODE_PADDING);
            const float64 badgeHeight =
                view->AvailabilityLabelOrNull->boundingRect().height() * view->AvailabilityLabelOrNull->scale() +
                NODE_PADDING;
            view->AvailabilityBadgeOrNull->setRect(0, 0, NODE_WIDTH, badgeHeight);
            view->AvailabilityBadgeOrNull->setPos(0, view->Frame->rect().height() + NODE_PADDING);
            view->AvailabilityLabelOrNull->setPos(NODE_PADDING, NODE_PADDING / 2);
        }
        if (view->ScriptBadgeOrNull != nullptr && view->ScriptLabelOrNull != nullptr)
        {
            const QString label = mScriptNotes.value(view->Id).Label;
            view->ScriptBadgeOrNull->setVisible(label.isEmpty() == false && hasReadableCards == true);
            SetScaledLabel(*view->ScriptLabelOrNull,
                           label,
                           viewScale,
                           CanvasLabelRole::Annotation,
                           NODE_WIDTH - 2 * NODE_PADDING);
            const float64 badgeHeight =
                view->ScriptLabelOrNull->boundingRect().height() * view->ScriptLabelOrNull->scale() + NODE_PADDING;
            const bool isBelowAvailability =
                view->AvailabilityBadgeOrNull != nullptr && view->AvailabilityBadgeOrNull->isVisible() == true;
            view->ScriptBadgeOrNull->setRect(0, 0, NODE_WIDTH, badgeHeight);
            view->ScriptBadgeOrNull->setPos(0,
                                            isBelowAvailability == true
                                                ? view->AvailabilityBadgeOrNull->pos().y() +
                                                      view->AvailabilityBadgeOrNull->rect().height() + NODE_PADDING
                                                : view->Frame->rect().height() + NODE_PADDING);
            view->ScriptLabelOrNull->setPos(NODE_PADDING, NODE_PADDING / 2);
        }
        if (view->TitleLabelOrNull != nullptr)
        {
            QGraphicsSimpleTextItem& title = *view->TitleLabelOrNull;
            title.setVisible(hasTitles);
            // Without port labels the card body has nothing to show, so in the overview the coloured header fills
            // the whole card and its one-line title centres in it, shortened at its end when it is too long; with
            // port rows showing, the title keeps to the header strip.
            const float64 headerHeight = hasPortLabels == true ? HEADER_HEIGHT : view->Frame->rect().height();
            SetScaledLabel(title,
                           hasDetails == true ? view->Title
                                              : (view->Id == GetOutputsNode() ? QStringLiteral("outputs") : view->Id),
                           viewScale,
                           CanvasLabelRole::Title,
                           NODE_WIDTH - 2 * NODE_PADDING,
                           GetTitleLineCapacity(title.font(), viewScale, headerHeight));
            const float64 titleHeight = title.boundingRect().height() * title.scale();
            if (view->HeaderOrNull != nullptr)
            {
                view->HeaderOrNull->setRect(0, 0, NODE_WIDTH, headerHeight);
            }
            title.setPos(NODE_PADDING, math::Max(0.0, (headerHeight - titleHeight) / 2));
        }
        for (bool isOutput : {false, true})
        {
            const QHash<QString, QGraphicsSimpleTextItem*>& labels =
                isOutput == true ? view->OutputLabels : view->InputLabels;
            const QHash<QString, QGraphicsEllipseItem*>& connectors =
                isOutput == true ? view->OutputItems : view->InputItems;
            for (QHash<QString, QGraphicsSimpleTextItem*>::const_iterator label = labels.cbegin();
                 label != labels.cend();
                 ++label)
            {
                QGraphicsSimpleTextItem& name = *label.value();
                name.setVisible(hasPortLabels);
                const float64 availableWidth = NODE_WIDTH / 2 - PORT_RADIUS - 2 * PORT_LABEL_GAP;
                SetScaledLabel(name, label.key(), viewScale, CanvasLabelRole::Annotation, availableWidth);
                const float64 x = isOutput == true ? NODE_WIDTH - PORT_RADIUS - PORT_LABEL_GAP -
                                                         name.boundingRect().width() * name.scale()
                                                   : PORT_RADIUS + PORT_LABEL_GAP;
                const float64 y = connectors.value(label.key())->rect().center().y();
                name.setPos(x, y - name.boundingRect().height() * name.scale() / 2);
            }
        }
        if (view->ActivityLabelOrNull != nullptr)
        {
            QGraphicsSimpleTextItem& activity = *view->ActivityLabelOrNull;
            // Titles only in the overview. An inactive card is a dimmed card; its caption is for the detailed view.
            const bool hasCompactCaption = hasPortLabels == true && hasReadableCards == true &&
                                           view->CompactActivityText.isEmpty() == false &&
                                           view->Frame->rect().height() * viewScale >= MINIMUM_STATUS_CARD_HEIGHT;
            activity.setVisible(hasDetails == true || hasCompactCaption == true);
            // In the detailed view the activity caption and the resource size share the feedback row: the size sits
            // at the right, and whichever does not fit is shortened (its full text stays in the tooltip).
            const float64 rowWidth = NODE_WIDTH - 2 * NODE_PADDING;
            float64 activityWidth = rowWidth;
            float64 sizeWidth = 0;
            if (hasDetails == true && view->SizeLabelOrNull != nullptr && view->SizeText.isEmpty() == false)
            {
                const float64 annotationScale =
                    math::Max(1.0, MINIMUM_LABEL_PIXEL_HEIGHT / (QFontMetricsF(activity.font()).height() * viewScale));
                const QFontMetricsF metrics(activity.font());
                const float64 naturalActivity = metrics.horizontalAdvance(view->ActivityText) * annotationScale;
                const float64 naturalSize = metrics.horizontalAdvance(view->SizeText) * annotationScale;
                sizeWidth = naturalActivity + PORT_LABEL_GAP + naturalSize <= rowWidth
                                ? naturalSize
                                : math::Min(naturalSize,
                                            math::Max(rowWidth * MINIMUM_SIZE_SHARE,
                                                      rowWidth - naturalActivity - PORT_LABEL_GAP));
                activityWidth = rowWidth - sizeWidth - PORT_LABEL_GAP;
            }
            SetScaledLabel(activity,
                           hasDetails == true ? view->ActivityText : view->CompactActivityText,
                           viewScale,
                           CanvasLabelRole::Annotation,
                           activityWidth);
            const float64 activityHeight = activity.boundingRect().height() * activity.scale();
            const float64 rowTop = view->Frame->rect().height() - NODE_PADDING / 2 - activityHeight;
            activity.setPos(NODE_PADDING, rowTop);
            if (view->SizeLabelOrNull != nullptr)
            {
                QGraphicsSimpleTextItem& size = *view->SizeLabelOrNull;
                size.setVisible(hasDetails == true && view->SizeText.isEmpty() == false);
                if (size.isVisible() == true)
                {
                    SetScaledLabel(size, view->SizeText, viewScale, CanvasLabelRole::Annotation, sizeWidth);
                    size.setPos(NODE_WIDTH - NODE_PADDING - size.boundingRect().width() * size.scale(), rowTop);
                }
            }
        }
    }
    if (mDiagnosticLabelOrNull != nullptr)
    {
        QGraphicsSimpleTextItem& label = *mDiagnosticLabelOrNull;
        const float64 availableWidth =
            mDiagnosticComparisonOrNull != nullptr ? viewport()->width() / viewScale : NODE_WIDTH - 2 * NODE_PADDING;
        SetScaledLabel(label,
                       hasReadableCards == true ? mDiagnosticText : QStringLiteral("!"),
                       viewScale,
                       CanvasLabelRole::Title,
                       hasReadableCards == true ? availableWidth : NODE_WIDTH / viewScale);
        if (mDiagnosticComparisonOrNull != nullptr)
        {
            QGraphicsSimpleTextItem& comparison = *mDiagnosticComparisonOrNull;
            comparison.setScale(ComputeCanvasLabelScale(comparison.font(), viewScale, CanvasLabelRole::Annotation));
            comparison.setPos(label.x(), label.y() + label.boundingRect().height() * label.scale() + NODE_PADDING);
            comparison.setVisible(hasReadableCards);
        }
    }
}

QJsonObject RenderGraphCanvas::configuration() const
{
    QJsonObject graph;
    if (mFile.isEmpty() == true || mDocument.GetGraph(mFile, graph) == false)
    {
        return {};
    }
    return FindConfiguration(graph, mConfiguration);
}

void RenderGraphCanvas::Rebuild()
{
    const RenderGraphViewState viewState = CaptureViewState();
    const QStringList selected = GetSelectedNodes();
    ClearDiagnostic();
    cancelLink();
    mIsDragging = false;
    mIsBoxSelecting = false;
    mSelectionBox->hide();
    mDragNodes.clear();
    mHoveredPort.clear();
    mHoveredNode.clear();
    qDeleteAll(mNodes);
    mNodes.clear();
    mHiddenSelection.clear();
    qDeleteAll(mEdges);
    mEdges.clear();
    mWireCounts.clear();
    mCommentsOrNull->Clear();
    mReroutesOrNull->Clear();
    mScene->clear();
    const QJsonObject record = configuration();
    if (record.isEmpty() == true)
    {
        mNudgeKey.clear();
        mNudges.clear();
        mNudgedCardCount = 0;
        rebuildNavigation();
        updateFramingControls();
        updateSemanticZoom(true);
        return;
    }
    QHash<QString, QPointF> authored;
    const QJsonArray positions =
        record.value(QStringLiteral("layout")).toObject().value(QStringLiteral("positions")).toArray();
    for (const QJsonValueConstRef position : positions)
    {
        const QJsonObject value = position.toObject();
        authored.insert(value.value(QStringLiteral("node")).toString(),
                        QPointF(value.value(QStringLiteral("x")).toInt(), value.value(QStringLiteral("y")).toInt()));
    }
    const QJsonArray edges = record.value(QStringLiteral("edges")).toArray();
    const QJsonArray nodes = record.value(QStringLiteral("nodes")).toArray();
    // Display-only placement for unplaced nodes: column = longest dependency path.
    QHash<QString, int32> columns;
    for (const QJsonValueConstRef node : nodes)
    {
        columns.insert(node.toObject().value(QStringLiteral("id")).toString(), 0);
    }
    for (int32 pass = 0; pass < nodes.size(); ++pass)
    {
        bool hasChanged = false;
        for (const QJsonValueConstRef edge : edges)
        {
            const QString source = GetEndpointNode(edge.toObject().value(QStringLiteral("from")).toString());
            const QString sink = GetEndpointNode(edge.toObject().value(QStringLiteral("to")).toString());
            if (columns.contains(source) == true && columns.contains(sink) == true &&
                columns.value(sink) <= columns.value(source))
            {
                columns.insert(sink, columns.value(source) + 1);
                hasChanged = true;
            }
        }
        if (hasChanged == false)
        {
            break;
        }
    }
    QHash<int32, float64> rows;
    QHash<QString, PassQueue> queues;
    int32 lastColumn = 0;
    // Identity and display title are distinct named strings.
    // NOLINTBEGIN(bugprone-easily-swappable-parameters)
    const auto addNode = [this](const QString& identity,
                                const QString& title,
                                RenderGraphDomain domain,
                                const RenderGraphNodePorts& ports,
                                QPointF position,
                                const QJsonArray& writableResources) {
        // NOLINTEND(bugprone-easily-swappable-parameters)
        QHash<QString, qsizetype> outputRows;
        qsizetype rowCount = qMax(ports.Inputs.size(), ports.Outputs.size());
        for (const QJsonValueConstRef value : writableResources)
        {
            const QJsonObject resource = value.toObject();
            for (qsizetype row = 0; row < ports.Inputs.size(); ++row)
            {
                if (ports.Inputs.at(row).Id == resource.value(QStringLiteral("target")).toString())
                {
                    outputRows.insert(resource.value(QStringLiteral("id")).toString(), row);
                    rowCount = qMax(rowCount, row + 1);
                }
            }
        }
        const float64 height =
            HEADER_HEIGHT + static_cast<float64>(rowCount) * PORT_SPACING + NODE_PADDING + FEEDBACK_HEIGHT;
        NodeView* view = new NodeView(mScene->addRect(QRectF(0, 0, NODE_WIDTH, height),
                                                      QPen(GetNodeBorder(), NODE_BORDER_WIDTH),
                                                      GetNodeBackground()));
        view->Id = identity;
        view->Domain = domain;
        view->Ports = ports;
        view->Frame->setPos(position);
        view->Frame->setData(0, identity);
        view->Frame->setFlag(QGraphicsItem::ItemIsSelectable);
        view->Frame->setToolTip(QStringLiteral("%1 (%2 domain)").arg(title, DescribeDomain(domain)));
        QGraphicsRectItem* header = new QGraphicsRectItem(QRectF(0, 0, NODE_WIDTH, HEADER_HEIGHT), view->Frame);
        header->setBrush(GetDomainColor(domain));
        header->setPen(Qt::NoPen);
        view->HeaderOrNull = header;
        view->HeaderColour = GetDomainColor(domain);
        QGraphicsSimpleTextItem* label = new QGraphicsSimpleTextItem(title, header);
        view->TitleLabelOrNull = label;
        view->Title = title;
        QFont font = label->font();
        font.setBold(true);
        label->setFont(font);
        label->setText(FitNodeTitle(QFontMetricsF(font), title, NODE_WIDTH - 2 * NODE_PADDING, 1));
        label->setToolTip(title);
        label->setBrush(GetCardLabelColour());
        label->setPos(NODE_PADDING, (HEADER_HEIGHT - label->boundingRect().height()) / 2);
        const auto addPort = [&view](const RenderGraphPort& port, qsizetype row, bool isOutput) {
            const float64 y = HEADER_HEIGHT + (static_cast<float64>(row) + 0.5) * PORT_SPACING;
            const float64 x = isOutput == true ? NODE_WIDTH : 0;
            QGraphicsEllipseItem* connector =
                new QGraphicsEllipseItem(QRectF(x - PORT_RADIUS, y - PORT_RADIUS, 2 * PORT_RADIUS, 2 * PORT_RADIUS),
                                         view->Frame);
            connector->setBrush(GetTypeColor(port.Type));
            connector->setPen(QPen(GetNodeBorder(), 1));
            connector->setToolTip(
                QStringLiteral(
                    "%1.%2 : %3\nRight-click to connect or disconnect. Dropping a new wire replaces the input source.")
                    .arg(view->Id, port.Id, port.Type));
            const QString portLabel =
                port.Type == QStringLiteral("SceneBakedLighting") && port.Id == QStringLiteral("bakedLighting")
                    ? QStringLiteral("Baked Lighting")
                    : port.Id;
            QGraphicsSimpleTextItem* name = new QGraphicsSimpleTextItem(portLabel, view->Frame);
            QFont small = name->font();
            small.setPointSize(LABEL_POINT_SIZE);
            name->setFont(small);
            name->setBrush(GetCardLabelColour());
            name->setToolTip(connector->toolTip());
            const float64 labelX =
                isOutput == true ? NODE_WIDTH - PORT_RADIUS - 4 - name->boundingRect().width() : PORT_RADIUS + 4;
            name->setPos(labelX, y - name->boundingRect().height() / 2);
            (isOutput == true ? view->OutputItems : view->InputItems).insert(port.Id, connector);
            (isOutput == true ? view->OutputLabels : view->InputLabels).insert(port.Id, name);
        };
        for (qsizetype i = 0; i < ports.Inputs.size(); ++i)
        {
            addPort(ports.Inputs.at(i), i, false);
        }
        for (qsizetype i = 0; i < ports.Outputs.size(); ++i)
        {
            addPort(ports.Outputs.at(i), outputRows.value(ports.Outputs.at(i).Id, i), true);
        }
        view->PlanBadgeOrNull = new QGraphicsRectItem(view->Frame);
        view->PlanBadgeOrNull->setBrush(GetNodeBackground());
        view->PlanBadgeOrNull->setPen(QPen(GetNodeBorder()));
        view->PlanBadgeOrNull->setAcceptedMouseButtons(Qt::NoButton);
        view->PlanBadgeOrNull->setData(0, QStringLiteral("#plan-badge:") + identity);
        view->PlanLabelOrNull = new QGraphicsSimpleTextItem(view->PlanBadgeOrNull);
        view->PlanLabelOrNull->setBrush(GetLabelColour());
        view->PlanBadgeOrNull->hide();
        view->AvailabilityBadgeOrNull = new QGraphicsRectItem(view->Frame);
        view->AvailabilityBadgeOrNull->setBrush(GetNodeBackground());
        view->AvailabilityBadgeOrNull->setPen(QPen(GetWarningColour()));
        view->AvailabilityBadgeOrNull->setData(0, QStringLiteral("#availability-badge:") + identity);
        view->AvailabilityLabelOrNull = new QGraphicsSimpleTextItem(view->AvailabilityBadgeOrNull);
        view->AvailabilityLabelOrNull->setBrush(GetWarningColour());
        view->AvailabilityBadgeOrNull->hide();
        view->ScriptBadgeOrNull = new QGraphicsRectItem(view->Frame);
        view->ScriptBadgeOrNull->setBrush(GetNodeBackground());
        view->ScriptBadgeOrNull->setData(0, QStringLiteral("#script-badge:") + identity);
        view->ScriptLabelOrNull = new QGraphicsSimpleTextItem(view->ScriptBadgeOrNull);
        view->ScriptBadgeOrNull->hide();
        view->ActivityLabelOrNull = new QGraphicsSimpleTextItem(view->Frame);
        view->SizeLabelOrNull = new QGraphicsSimpleTextItem(view->Frame);
        for (QGraphicsSimpleTextItem* annotation : {view->ActivityLabelOrNull, view->SizeLabelOrNull})
        {
            QFont small = annotation->font();
            small.setPointSize(LABEL_POINT_SIZE);
            annotation->setFont(small);
            annotation->setBrush(GetCardLabelColour());
        }
        view->ActivityLabelOrNull->setPos(NODE_PADDING, height - FEEDBACK_HEIGHT);
        view->SizeLabelOrNull->setPos(NODE_PADDING, height - FEEDBACK_HEIGHT);
        mNodes.insert(identity, view);
        return view;
    };
    for (const QJsonValueConstRef value : nodes)
    {
        const QJsonObject node = value.toObject();
        const QString identity = node.value(QStringLiteral("id")).toString();
        const QString kind = node.value(QStringLiteral("kind")).toString();
        RenderGraphNodePorts ports;
        const bool hasPorts = GetRenderGraphNodePorts(mDocument, node, ports);
        if (IsSceneBundleExpanded(identity) == false)
        {
            HideUnusedSceneMembers(record, node, ports);
        }
        const int32 column = columns.value(identity);
        lastColumn = qMax(lastColumn, column);
        const float64 row = rows.value(column);
        const QPointF position =
            authored.contains(identity) == true ? authored.value(identity) : QPointF(column * COLUMN_SPACING, row);
        NodeView* view =
            addNode(identity,
                    identity + QStringLiteral(" : ") + kind +
                        (hasPorts == true ? QString() : QStringLiteral(" (missing source)")),
                    GetRenderGraphDomain(kind),
                    ports,
                    position,
                    IsPipelineNode(kind) == true ? node.value(QStringLiteral("outputs")).toArray() : QJsonArray{});
        view->Kind = kind;
        const PassQueue queue =
            kind == QStringLiteral("Subgraph") ? FindSubgraphQueue(mDocument, node, 0, queues) : GetPassQueue(kind);
        if (queue != PassQueue::None && view->HeaderOrNull != nullptr)
        {
            view->HeaderColour = GetQueueColour(queue);
            view->HeaderOrNull->setBrush(view->HeaderColour);
            view->QueueDescription = DescribeQueue(queue);
        }
        rows.insert(column, row + qMax(ROW_SPACING, view->Frame->rect().height() + NODE_ROW_GAP));
    }
    const QVector<RenderGraphPort> inputs =
        ReadRenderGraphInterfacePorts(record.value(QStringLiteral("inputs")).toArray());
    if (inputs.isEmpty() == false)
    {
        NodeView* view = addNode(GetInputNode(),
                                 QStringLiteral("input (configuration)"),
                                 RenderGraphDomain::Interface,
                                 {{}, inputs},
                                 QPointF(-COLUMN_SPACING, 0),
                                 {});
        view->IsMovable = false;
    }
    QVector<CanvasLink> links;
    const QJsonArray outputs = record.value(QStringLiteral("outputs")).toArray();
    if (outputs.isEmpty() == false)
    {
        NodeView* view = addNode(GetOutputsNode(),
                                 QStringLiteral("outputs (configuration)"),
                                 RenderGraphDomain::Interface,
                                 {ReadRenderGraphInterfacePorts(outputs), {}},
                                 QPointF((lastColumn + 1) * COLUMN_SPACING, 0),
                                 {});
        view->IsMovable = false;
        for (const QJsonValueConstRef output : outputs)
        {
            const QString source = output.toObject().value(QStringLiteral("source")).toString();
            if (source.isEmpty() == false)
            {
                links.append(
                    {source,
                     GetOutputsNode() + QLatin1Char('.') + output.toObject().value(QStringLiteral("id")).toString(),
                     true});
            }
        }
    }
    for (const QJsonValueConstRef value : edges)
    {
        links.append({value.toObject().value(QStringLiteral("from")).toString(),
                      value.toObject().value(QStringLiteral("to")).toString(),
                      true});
    }
    for (const CanvasLink& link : std::as_const(links))
    {
        mEdges.append(new EdgeView(link, mScene->addPath(QPainterPath(), QPen(GetEdgeColour(), RESTING_EDGE_WIDTH))));
    }
    {
        QSet<QString> savedCards;
        for (QHash<QString, QPointF>::const_iterator iterator = authored.cbegin(); iterator != authored.cend();
             ++iterator)
        {
            savedCards.insert(iterator.key());
        }
        settleAuthoredCards(authored);
        placeDisplayCards(savedCards);
    }
    mReroutesOrNull->Rebuild(record);
    for (EdgeView* edge : std::as_const(mEdges))
    {
        mReroutesOrNull->BindWire(edge->From, edge->To, *edge->Path);
        edge->Path->setZValue(RESTING_EDGE_DEPTH);
        if (edge->IsEditable == false)
        {
            edge->Path->setPen(
                QPen(GetCanvasColour(design::ThemeColour::TextHudQuiet), UNAVAILABLE_EDGE_WIDTH, Qt::DashLine));
            edge->Path->setToolTip(QStringLiteral("Configuration output %1").arg(GetEndpointPort(edge->To)));
        }
        else
        {
            edge->Path->setToolTip(
                QStringLiteral("%1 → %2 (select and press Delete to disconnect)").arg(edge->From, edge->To));
        }
    }
    updateEdges();
    for (const QString& node : selected)
    {
        if (mNodes.contains(node) == true)
        {
            mNodes.value(node)->Frame->setSelected(true);
        }
    }
    rebuildNavigation();
    refreshFeedback();
    updateSelection();
    mCommentsOrNull->Rebuild(record);
    RefreshPlanOverlay();
    QRectF nodeBounds = mCommentsOrNull->GetBounds().united(mReroutesOrNull->GetBounds());
    for (const NodeView* view : std::as_const(mNodes))
    {
        if (view->Frame->isVisible() == true)
        {
            nodeBounds = nodeBounds.united(view->Frame->sceneBoundingRect());
        }
    }
    mScene->setSceneRect(
        nodeBounds.adjusted(-SCENE_SCROLL_PADDING, -SCENE_SCROLL_PADDING, SCENE_SCROLL_PADDING, SCENE_SCROLL_PADDING));
    applyViewTransform(viewState);
    updateSemanticZoom(true);
    refreshTidySuggestion();
}

void RenderGraphCanvas::SetReferenceSize(const QSize& size)
{
    if (mReferenceSize != size)
    {
        mReferenceSize = size;
        refreshFeedback();
        Q_EMIT ReferenceSizeChanged(size);
    }
}

void RenderGraphCanvas::refreshFeedback()
{
    QHash<QString, RenderGraphResourceFeedback> resourceCache;
    const QJsonObject record = configuration();
    const QHash<QString, RenderGraphActivityFeedback> activity =
        InspectRenderGraphActivity(mDocument, mFile, mConfiguration);
    mAvailability = mFile.isEmpty() == true
                        ? RenderGraphConfigurationAvailability{}
                        : InspectRenderGraphAvailability(mDocument, mFile, mConfiguration, mDeviceProfile);
    mAvailabilityNotice->setText(mAvailability.Summary);
    mAvailabilityNotice->setVisible(mAvailability.Summary.isEmpty() == false);
    placeAvailabilityNotice();
    const auto findSource = [&record](const QString& endpoint) {
        if (endpoint.startsWith(GetOutputsNode() + QLatin1Char('.')) == true)
        {
            for (const QJsonValueConstRef value : record.value(QStringLiteral("outputs")).toArray())
            {
                const QJsonObject output = value.toObject();
                if (output.value(QStringLiteral("id")).toString() == GetEndpointPort(endpoint))
                {
                    return output.value(QStringLiteral("source")).toString();
                }
            }
        }
        for (const QJsonValueConstRef value : record.value(QStringLiteral("edges")).toArray())
        {
            if (value.toObject().value(QStringLiteral("to")).toString() == endpoint)
            {
                return value.toObject().value(QStringLiteral("from")).toString();
            }
        }
        return QString();
    };
    for (NodeView* view : std::as_const(mNodes))
    {
        const RenderGraphActivityFeedback state = activity.value(view->Id);
        const bool isInterface = view->Domain == RenderGraphDomain::Interface;
        const RenderGraphAvailabilityFeedback availability = mAvailability.Nodes.value(view->Id);
        view->IsUnavailable = availability.Availability != RenderGraphAvailability::Available;
        view->AvailabilityText = availability.Label;
        view->ActivityOpacity = (state.Activity == RenderGraphActivity::Inactive ||
                                 state.Activity == RenderGraphActivity::Disabled || view->IsUnavailable == true) &&
                                        isInterface == false
                                    ? INACTIVE_OPACITY
                                    : 1;
        view->SetOpacity(view->ActivityOpacity, 1);
        if (view->HeaderOrNull != nullptr)
        {
            view->HeaderOrNull->setBrush(view->IsUnavailable == true ? GetDomainColor(RenderGraphDomain::Interface)
                                                                     : view->HeaderColour);
        }
        if (view->AvailabilityBadgeOrNull != nullptr)
        {
            view->AvailabilityBadgeOrNull->setToolTip(availability.Explanation);
        }
        if (view->ScriptBadgeOrNull != nullptr && view->ScriptLabelOrNull != nullptr)
        {
            const RenderGraphScriptNote note = mScriptNotes.value(view->Id);
            view->ScriptBadgeOrNull->setPen(QPen(note.IsProblem == true ? GetWarningColour() : GetNodeBorder()));
            view->ScriptBadgeOrNull->setToolTip(note.Explanation);
            view->ScriptLabelOrNull->setBrush(note.IsProblem == true ? GetWarningColour() : GetLabelColour());
        }
        QString explanation = isInterface == true
                                  ? QStringLiteral("Configuration interface. Library inspection assumes all exposed "
                                                   "outputs are requested; caller instances can use fewer.")
                                  : state.Explanation;
        if (explanation.isEmpty() == true)
        {
            explanation = QStringLiteral("Activity unknown: the draft cannot be inspected within the authoring bounds. "
                                         "Validate for diagnostics.");
        }
        const QString label = isInterface == true             ? QStringLiteral("Configuration interface")
                              : state.Label.isEmpty() == true ? QStringLiteral("Activity unknown")
                                                              : state.Label;
        view->ActivityText = label;
        view->CompactActivityText = isInterface == true                               ? QStringLiteral("Interface")
                                    : state.Activity == RenderGraphActivity::Retained ? QStringLiteral("Draft route")
                                    : state.Activity == RenderGraphActivity::Inactive ? QString()
                                    : state.Activity == RenderGraphActivity::Disabled
                                        ? QStringLiteral("Disabled")
                                        : QStringLiteral("Activity unknown");
        if (view->ActivityLabelOrNull != nullptr)
        {
            view->ActivityLabelOrNull->setText(QFontMetricsF(view->ActivityLabelOrNull->font())
                                                   .elidedText(label, Qt::ElideRight, NODE_WIDTH - 2 * NODE_PADDING));
            view->ActivityLabelOrNull->setToolTip(explanation);
        }
        QString sizeLabel;
        QSet<QString> sizes;
        QStringList resources;
        for (bool isOutput : {true, false})
        {
            const QVector<RenderGraphPort>& ports = isOutput == true ? view->Ports.Outputs : view->Ports.Inputs;
            for (const RenderGraphPort& port : ports)
            {
                const QString endpoint = view->Id + QLatin1Char('.') + port.Id;
                const QString source = isOutput == true ? endpoint : findSource(endpoint);
                QString tooltip = QStringLiteral("%1 : %2").arg(endpoint, port.Type);
                if (isOutput == false)
                {
                    tooltip += source.isEmpty() == true ? QStringLiteral("\nUnconnected input")
                                                        : QStringLiteral("\nSource: ") + source;
                }
                if (port.Type == QStringLiteral("ColorTexture") || port.Type == QStringLiteral("DepthTexture") ||
                    port.Type == QStringLiteral("Texture") || port.Type == QStringLiteral("RenderSize") ||
                    port.Type == QStringLiteral("Buffer"))
                {
                    if (resourceCache.contains(source) == false)
                    {
                        resourceCache.insert(
                            source,
                            DescribeRenderGraphResource(mDocument, mFile, mConfiguration, source, mReferenceSize));
                    }
                    const RenderGraphResourceFeedback resource = resourceCache.value(source);
                    tooltip += QLatin1Char('\n') + resource.Description;
                    resources.append(endpoint + QStringLiteral(": ") + resource.Description);
                    sizes.insert(resource.SizeLabel);
                    if (sizeLabel.isEmpty() == true)
                    {
                        sizeLabel = resource.SizeLabel;
                    }
                }
                tooltip += QStringLiteral("\nRight-click to connect/disconnect; drag an output onto an input to check "
                                          "compatibility or replace its source.");
                QGraphicsSimpleTextItem* portLabelOrNull =
                    (isOutput == true ? view->OutputLabels : view->InputLabels).value(port.Id, nullptr);
                if (portLabelOrNull != nullptr)
                {
                    portLabelOrNull->setToolTip(tooltip);
                }
                QGraphicsEllipseItem* connectorOrNull =
                    (isOutput == true ? view->OutputItems : view->InputItems).value(port.Id, nullptr);
                if (connectorOrNull != nullptr)
                {
                    if (connectorOrNull == mLinkPortOrNull)
                    {
                        mLinkPortTooltip = tooltip;
                    }
                    else
                    {
                        connectorOrNull->setToolTip(tooltip);
                    }
                }
            }
        }
        if (sizes.size() > 1)
        {
            // Short enough to fit beside the activity caption; the label's tooltip lists each port's size.
            sizeLabel = QStringLiteral("Mixed sizes");
        }
        if (view->Kind == QStringLiteral("Switch"))
        {
            const QJsonObject node = FindNode(configuration(), view->Id);
            sizeLabel = QStringLiteral("Using %1").arg(GetSelectedSwitchInput(node));
            resources.append(QStringLiteral("Right-click and choose Select Input to switch color sources."));
        }
        if (view->Kind == QStringLiteral("Accumulate"))
        {
            const QJsonObject node = FindNode(configuration(), view->Id);
            sizeLabel = QStringLiteral("Mean · %1 samples").arg(node.value(QStringLiteral("samples")).toInt());
            resources.append(QStringLiteral("Linear RGB accumulation before display conversion. "
                                            "Resets on camera, scene, size or shader replacement. "
                                            "Disable this node for individual samples."));
        }
        if (view->Kind == QStringLiteral("Denoise"))
        {
            const QJsonObject node = FindNode(configuration(), view->Id);
            sizeLabel = QStringLiteral("OIDN · %1").arg(node.value(QStringLiteral("quality")).toString());
            resources.append(QStringLiteral("Linear HDR denoising before ToneMap. Requires OIDN and Metal. "
                                            "Fast favors previews; Balanced favors interaction; High favors quality."));
        }
        if (view->Kind == QStringLiteral("ToneMap"))
        {
            const QJsonObject node = FindNode(configuration(), view->Id);
            const QString curve = node.value(QStringLiteral("curve")).toString(QStringLiteral("Reinhard"));
            sizeLabel =
                QStringLiteral("%1 · %2× exposure").arg(curve).arg(node.value(QStringLiteral("exposure")).toDouble());
            resources.append(QStringLiteral("Exposure, %1 compression and sRGB encoding after optional linear "
                                            "accumulation, or inside a clustered deferred lighting resolve. "
                                            "Disable for clamped linear RGB.")
                                 .arg(curve));
        }
        if (view->Kind == QStringLiteral("Antialias"))
        {
            const QJsonObject node = FindNode(configuration(), view->Id);
            const QString mode = node.value(QStringLiteral("mode")).toString();
            sizeLabel = QStringLiteral("FXAA · %1").arg(mode);
            resources.append(
                mode == QStringLiteral("Off")
                    ? QStringLiteral("Unfiltered. Off adds no pass and no intermediate image.")
                    : QStringLiteral("Smooths visible edges of the display image, after ToneMap and "
                                     "overlays. Adds one fullscreen pass and one intermediate image. Ray and "
                                     "compute images pass through unchanged."));
        }
        if (view->IsUnavailable == true)
        {
            resources.prepend(availability.Explanation);
        }
        const QString queue =
            view->QueueDescription.isEmpty() == true
                ? QString()
                : (view->Kind == QStringLiteral("Subgraph") ? QStringLiteral(" · heaviest work: %1 passes")
                                                            : QStringLiteral(" · %1 pass"))
                      .arg(view->QueueDescription);
        view->Frame->setToolTip(view->Id + QStringLiteral(" : ") + view->Kind + queue + QStringLiteral("\n") +
                                explanation + QLatin1Char('\n') + resources.join(QLatin1Char('\n')));
        if (view->SizeLabelOrNull != nullptr)
        {
            view->SizeText = sizeLabel;
            view->SizeLabelOrNull->setText(sizeLabel);
            view->SizeLabelOrNull->setToolTip(resources.join(QLatin1Char('\n')));
        }
    }
    updateConnectionHighlight();
    updateSemanticZoom(true);
}

// Thanks to Horowitz, Blinn and Heer, Declarative Dragging (UIST '26, §4):
// show the admitted edit before release. https://declarative-dragging.github.io/D2.pdf
QString RenderGraphCanvas::previewAdmittedLink(const QString& endpoint)
{
    for (const EdgeView* edge : std::as_const(mEdges))
    {
        if (edge->To != endpoint)
        {
            continue;
        }
        if (edge->From == mLinkFrom)
        {
            return QStringLiteral("Already connected: %1 → %2.").arg(mLinkFrom, endpoint);
        }
        QPen marker(GetLabelColour(), FOCUSED_EDGE_WIDTH, Qt::DashLine);
        marker.setCosmetic(true);
        mDisplacedWireOrNull = mScene->addPath(edge->Path->path(), marker);
        // Above ordinary wires, below the cards and the candidate connection.
        mDisplacedWireOrNull->setZValue(-0.5);
        mDisplacedWireOrNull->setAcceptedMouseButtons(Qt::NoButton);
        return QStringLiteral("Replace source at %1\nCurrent: %2\nProposed: %3").arg(endpoint, edge->From, mLinkFrom);
    }
    return QStringLiteral("Compatible: %1 → %2. Drop to connect.").arg(mLinkFrom, endpoint);
}

void RenderGraphCanvas::previewLinkAt(QPoint pointer)
{
    mLinkPointer = pointer;
    const QPointF position = mapToScene(pointer);
    mLinkPreviewOrNull->setPath(MakeCurve(GetPortPosition(mLinkFrom, true), position));
    updateLinkFeedback(position);
}

void RenderGraphCanvas::updateLinkFeedback(QPointF position)
{
    const auto positionHint = [this, position]() {
        if (mLinkHintOrNull == nullptr)
        {
            return;
        }
        const QRectF visible = mapToScene(viewport()->rect())
                                   .boundingRect()
                                   .adjusted(NODE_PADDING, NODE_PADDING, -NODE_PADDING, -NODE_PADDING);
        const QRectF hint = mLinkHintOrNull->boundingRect();
        mLinkHintOrNull->setPos(
            math::Max(visible.left(), math::Min(position.x() + LINK_HINT_OFFSET, visible.right() - hint.width())),
            math::Max(visible.top(), math::Min(position.y() + LINK_HINT_OFFSET, visible.bottom() - hint.height())));
    };
    bool isOutput = false;
    const QString endpoint = portAt(position, isOutput);
    // The wire leaves its own card first; that body is not a drop target.
    const QString hoveredNode = endpoint.isEmpty() == true ? nodeAt(position) : QString();
    const QString bodyNode = hoveredNode != GetEndpointNode(mLinkFrom) ? hoveredNode : QString();
    if (endpoint == mLinkEndpoint && isOutput == mIsLinkTargetOutput && bodyNode == mLinkNode &&
        mLinkHintOrNull != nullptr && mLinkHintOrNull->isVisible() == true)
    {
        positionHint();
        snapLinkPreview();
        return;
    }
    clearLinkTarget();
    mLinkEndpoint = endpoint;
    mIsLinkTargetOutput = isOutput;
    mLinkNode = bodyNode;
    QString message = QStringLiteral("Drop on an input port to connect or replace its source, on a node to add a "
                                     "matching input, or on empty canvas to add a connected node.");
    QColor color = GetEdgeColour();
    if (bodyNode.isEmpty() == false)
    {
        message = previewBodyLink(bodyNode, color);
    }
    else if (endpoint.isEmpty() == false && (endpoint != mLinkFrom || isOutput == false))
    {
        const RenderGraphLinkCheck check =
            isOutput == true ? RenderGraphLinkCheck{QStringLiteral("Port"),
                                                    QStringLiteral("Links end at an input; this is an output.")}
                             : CheckRenderGraphLink(mDocument, mFile, mConfiguration, mLinkFrom, endpoint, true);
        color = (check.IsLegal() == true ? GetLinkAcceptColour() : GetLinkRejectColour());
        message =
            check.IsLegal() == true ? previewAdmittedLink(endpoint) : check.Code + QStringLiteral(": ") + check.Reason;
        NodeView* viewOrNull = mNodes.value(GetEndpointNode(endpoint), nullptr);
        if (viewOrNull != nullptr)
        {
            mLinkPortOrNull = (isOutput == true ? viewOrNull->OutputItems : viewOrNull->InputItems)
                                  .value(GetEndpointPort(endpoint), nullptr);
            if (mLinkPortOrNull != nullptr)
            {
                mLinkPortTooltip = mLinkPortOrNull->toolTip();
                mLinkPortOrNull->setToolTip(message);
                mLinkPortOrNull->setPen(QPen(color, 2));
            }
        }
    }
    if (mLinkHintOrNull != nullptr)
    {
        mLinkHintOrNull->setDefaultTextColor(GetLabelColour());
        mLinkHintOrNull->setPlainText(message);
        mLinkHintOrNull->show();
        positionHint();
    }
    if (mLinkPreviewOrNull != nullptr)
    {
        mLinkPreviewOrNull->setPen(QPen(color, 2));
        mLinkPreviewOrNull->show();
    }
    snapLinkPreview();
}

QString RenderGraphCanvas::findFreeInput(const QString& from, const QString& node) const
{
    const NodeView* viewOrNull = mNodes.value(node, nullptr);
    if (viewOrNull == nullptr)
    {
        return {};
    }
    for (const RenderGraphPort& port : viewOrNull->Ports.Inputs)
    {
        const QString endpoint = node + QLatin1Char('.') + port.Id;
        // Hidden Scene bundle members are skipped: a drop connects what the card shows.
        if (viewOrNull->InputItems.contains(port.Id) == true &&
            CheckRenderGraphLink(mDocument, mFile, mConfiguration, from, endpoint, false).IsLegal() == true)
        {
            return endpoint;
        }
    }
    return {};
}

// A drop on the card is unambiguous, so the target shows as soon as the wire enters it, with no dwell.
// Thanks to Horowitz, Blinn and Heer, Declarative Dragging (UIST '26, §4): show the admitted edit before release.
// https://declarative-dragging.github.io/D2.pdf
QString RenderGraphCanvas::previewBodyLink(const QString& node, QColor& outColour)
{
    NodeView* viewOrNull = mNodes.value(node, nullptr);
    if (viewOrNull == nullptr)
    {
        outColour = GetEdgeColour();
        return {};
    }
    mLinkBodyInput = findFreeInput(mLinkFrom, node);
    if (mLinkBodyInput.isEmpty() == false)
    {
        outColour = GetLinkAcceptColour();
        const QString message =
            QStringLiteral("Connect to %1: %2 → %1. Drop to connect.").arg(mLinkBodyInput, mLinkFrom);
        mLinkPortOrNull = viewOrNull->InputItems.value(GetEndpointPort(mLinkBodyInput), nullptr);
        if (mLinkPortOrNull != nullptr)
        {
            mLinkPortTooltip = mLinkPortOrNull->toolTip();
            mLinkPortOrNull->setToolTip(message);
            mLinkPortOrNull->setPen(QPen(outColour, 2));
        }
        return message;
    }
    const RenderGraphNewInputPlan plan = PlanRenderGraphNewInput(mDocument, mFile, mConfiguration, mLinkFrom, node);
    if (plan.IsLegal() == false)
    {
        outColour = GetLinkRejectColour();
        return DescribeRenderGraphNewInput(plan, mLinkFrom);
    }
    outColour = GetLinkAcceptColour();
    // The new row sits below the card's last input, where the port will appear once it is added.
    const float64 y = HEADER_HEIGHT + (static_cast<float64>(viewOrNull->Ports.Inputs.size()) + 0.5) * PORT_SPACING;
    QPen outline(outColour, 1, Qt::DashLine);
    outline.setCosmetic(true);
    mLinkNewInputOrNull =
        new QGraphicsRectItem(QRectF(-PORT_RADIUS, y - PORT_SPACING / 2, NODE_WIDTH / 2 + PORT_RADIUS, PORT_SPACING),
                              viewOrNull->Frame);
    mLinkNewInputOrNull->setPen(outline);
    mLinkNewInputOrNull->setBrush(GetNodeBackground());
    mLinkNewInputOrNull->setAcceptedMouseButtons(Qt::NoButton);
    mLinkNewInputOrNull->setFlag(QGraphicsItem::ItemIgnoresParentOpacity);
    mLinkNewInputOrNull->setData(0, QStringLiteral("#new-input:") + plan.To);
    QGraphicsEllipseItem* connector =
        new QGraphicsEllipseItem(QRectF(-PORT_RADIUS, y - PORT_RADIUS, 2 * PORT_RADIUS, 2 * PORT_RADIUS),
                                 mLinkNewInputOrNull);
    connector->setPen(outline);
    connector->setBrush(GetTypeColor(plan.Type));
    QGraphicsSimpleTextItem* label =
        new QGraphicsSimpleTextItem(QStringLiteral("+ %1 : %2").arg(plan.Port, plan.Type), mLinkNewInputOrNull);
    QFont small = label->font();
    small.setPointSize(LABEL_POINT_SIZE);
    label->setFont(small);
    label->setBrush(GetCardLabelColour());
    label->setPos(PORT_RADIUS + PORT_LABEL_GAP, y - label->boundingRect().height() / 2);
    mLinkNewInputPosition = viewOrNull->Frame->mapToScene(QPointF(0, y));
    return DescribeRenderGraphNewInput(plan, mLinkFrom) + QStringLiteral(". Drop to add; Undo removes both.");
}

void RenderGraphCanvas::snapLinkPreview()
{
    if (mLinkPreviewOrNull == nullptr || mLinkFrom.isEmpty() == true)
    {
        return;
    }
    if (mLinkBodyInput.isEmpty() == false)
    {
        mLinkPreviewOrNull->setPath(
            MakeCurve(GetPortPosition(mLinkFrom, true), GetPortPosition(mLinkBodyInput, false)));
    }
    else if (mLinkNewInputOrNull != nullptr)
    {
        mLinkPreviewOrNull->setPath(MakeCurve(GetPortPosition(mLinkFrom, true), mLinkNewInputPosition));
    }
}

bool RenderGraphCanvas::IsSceneBundleExpanded(const QString& node) const
{
    return mExpandedSceneBundles.contains(mFile + QLatin1Char('#') + mConfiguration + QLatin1Char('/') + node);
}
void RenderGraphCanvas::SetSceneBundleExpanded(const QString& node, bool isExpanded)
{
    const QString key = mFile + QLatin1Char('#') + mConfiguration + QLatin1Char('/') + node;
    mExpandedSceneBundles.removeAll(key);
    if (isExpanded == true)
    {
        mExpandedSceneBundles.append(key);
    }
    ShowConfiguration(mFile, mConfiguration);
}

bool RenderGraphCanvas::IsWireCollapsed(const QString& from, const QString& to) const
{
    return mCommentsOrNull->GetCollapsedFrame(GetEndpointNode(from)).isEmpty() == false ||
           mCommentsOrNull->GetCollapsedFrame(GetEndpointNode(to)).isEmpty() == false;
}

void RenderGraphCanvas::RefreshCommentPresentation()
{
    const RenderGraphViewState viewState = CaptureViewState();
    const QStringList selection = GetSelectedNodes();
    // Qt clears selection when hiding a card. Retain the logical IDs before changing visibility.
    mHiddenSelection = selection;
    for (NodeView* view : std::as_const(mNodes))
    {
        view->Frame->setVisible(mCommentsOrNull->GetCollapsedFrame(view->Id).isEmpty());
    }
    SelectNodes(selection);
    updateEdges();
    updateConnectionHighlight();
    QRectF bounds = mCommentsOrNull->GetBounds().united(mReroutesOrNull->GetBounds());
    for (const NodeView* view : std::as_const(mNodes))
    {
        if (view->Frame->isVisible() == true)
        {
            bounds = bounds.united(view->Frame->sceneBoundingRect());
        }
    }
    // Revealed nodes may be outside the compact stage's former scroll range. Growing it must
    // preserve the current view; explicit search/diagnostic reveal performs the subsequent pan.
    mScene->setSceneRect(mScene->sceneRect().united(
        bounds.adjusted(-SCENE_SCROLL_PADDING, -SCENE_SCROLL_PADDING, SCENE_SCROLL_PADDING, SCENE_SCROLL_PADDING)));
    applyViewTransform(viewState);
}

void RenderGraphCanvas::updateEdges()
{
    // In a dense configuration the wires leaving one output share a straight stub before they fork, so a hub's
    // fan reads as one bus line instead of a spray. Port positions are read once per wire for both passes.
    struct Ends final
    {
        QPointF From;
        QPointF To;
    };
    QVector<Ends> ends;
    ends.reserve(mEdges.size());
    QHash<QString, BundleStats> bundles;
    const bool isDense = mEdges.size() >= DENSE_GRAPH_EDGE_COUNT;
    for (const EdgeView* edge : std::as_const(mEdges))
    {
        const QPointF from = GetPortPosition(edge->From, true);
        const QPointF to = GetPortPosition(edge->To, false);
        ends.append({from, to});
        if (isDense == true && from.isNull() == false && to.isNull() == false)
        {
            BundleStats& stats = bundles[edge->From];
            ++stats.WireCount;
            if (to.x() > from.x())
            {
                stats.NearestGap =
                    stats.NearestGap == 0 ? to.x() - from.x() : qMin(stats.NearestGap, to.x() - from.x());
            }
        }
    }
    for (qsizetype index = 0; index < mEdges.size(); ++index)
    {
        EdgeView* edge = mEdges.at(index);
        const QString sourceStage = mCommentsOrNull->GetCollapsedFrame(GetEndpointNode(edge->From));
        const QString destinationStage = mCommentsOrNull->GetCollapsedFrame(GetEndpointNode(edge->To));
        edge->Path->setVisible(sourceStage.isEmpty() == true || sourceStage != destinationStage);
        const QPointF from = ends.at(index).From;
        const QPointF to = ends.at(index).To;
        if (from.isNull() == true || to.isNull() == true)
        {
            // A dangling endpoint stays visible as a short stub; validation names it.
            edge->Path->setPath(QPainterPath());
            continue;
        }
        edge->Span = to.x() >= from.x() ? to.x() - from.x() : LONG_EDGE_SPAN;
        QPainterPath path(from);
        QPointF previous = from;
        const QVector<QPointF> points = IsWireCollapsed(edge->From, edge->To) == true
                                            ? QVector<QPointF>{}
                                            : mReroutesOrNull->GetPoints(edge->From, edge->To);
        if (points.isEmpty() == true && isDense == true && to.x() > from.x())
        {
            // Authored reroute points are never replaced; a forward wire from a busy output joins its bus.
            const BundleStats stats = bundles.value(edge->From);
            const float64 stub = qMin(BUNDLE_STUB_LENGTH, stats.NearestGap * BUNDLE_STUB_SHARE);
            if (stats.WireCount >= BUNDLE_MINIMUM_WIRES && stub >= BUNDLE_MINIMUM_STUB)
            {
                previous = from + QPointF(stub, 0);
                path.lineTo(previous);
            }
        }
        for (QPointF point : points)
        {
            path.connectPath(MakeCurve(previous, point));
            previous = point;
        }
        path.connectPath(MakeCurve(previous, to));
        edge->Path->setPath(path);
    }
    mReroutesOrNull->RefreshStyles();
}

int32 RenderGraphCanvas::findRerouteSegment(const QString& from, const QString& to, QPointF position) const
{
    QVector<QPointF> points = mReroutesOrNull->GetPoints(from, to);
    points.prepend(GetPortPosition(from, true));
    points.append(GetPortPosition(to, false));
    QPainterPathStroker stroker;
    stroker.setWidth(EDGE_HIT_WIDTH);
    for (int32 index = 0; index + 1 < points.size(); ++index)
    {
        if (stroker.createStroke(MakeCurve(points.at(index), points.at(index + 1))).contains(position) == true)
        {
            return index;
        }
    }
    return static_cast<int32>(points.size()) - 2;
}

int32 RenderGraphCanvas::GetNodeCount() const
{
    int32 count = 0;
    for (const NodeView* node : std::as_const(mNodes))
    {
        count += node->Domain == RenderGraphDomain::Interface ? 0 : 1;
    }
    return count;
}

int32 RenderGraphCanvas::GetEdgeCount() const
{
    int32 count = 0;
    for (const EdgeView* edge : std::as_const(mEdges))
    {
        count += edge->IsEditable == true ? 1 : 0;
    }
    return count;
}

bool RenderGraphCanvas::HasNode(const QString& node) const
{
    return mNodes.contains(node);
}

QPointF RenderGraphCanvas::GetNodePosition(const QString& node) const
{
    const NodeView* viewOrNull = mNodes.value(node, nullptr);
    return viewOrNull == nullptr ? QPointF() : viewOrNull->Frame->pos();
}

QPointF RenderGraphCanvas::GetPortPosition(const QString& endpoint, bool isOutput) const
{
    const QGraphicsEllipseItem* boundaryOrNull = mCommentsOrNull->GetBoundaryPortOrNull(endpoint, isOutput);
    if (boundaryOrNull != nullptr)
    {
        return boundaryOrNull->mapToScene(boundaryOrNull->rect().center());
    }
    const NodeView* viewOrNull = mNodes.value(GetEndpointNode(endpoint), nullptr);
    if (viewOrNull == nullptr)
    {
        return {};
    }
    const QGraphicsEllipseItem* connectorOrNull =
        (isOutput == true ? viewOrNull->OutputItems : viewOrNull->InputItems).value(GetEndpointPort(endpoint), nullptr);
    return connectorOrNull == nullptr ? QPointF() : connectorOrNull->mapToScene(connectorOrNull->rect().center());
}

QString RenderGraphCanvas::GetPortType(const QString& endpoint, bool isOutput) const
{
    const NodeView* viewOrNull = mNodes.value(GetEndpointNode(endpoint), nullptr);
    return viewOrNull == nullptr ? QString{}
                                 : FindType(isOutput == true ? viewOrNull->Ports.Outputs : viewOrNull->Ports.Inputs,
                                            GetEndpointPort(endpoint));
}

RenderGraphDomain RenderGraphCanvas::GetNodeDomain(const QString& node) const
{
    const NodeView* viewOrNull = mNodes.value(node, nullptr);
    return viewOrNull == nullptr ? RenderGraphDomain::Interface : viewOrNull->Domain;
}

void RenderGraphCanvas::SelectNode(const QString& node)
{
    SelectNodes(node.isEmpty() == true ? QStringList{} : QStringList{node});
}

void RenderGraphCanvas::SelectNodes(const QStringList& nodes)
{
    QStringList ordered = nodes;
    ordered.sort();
    if (ordered != GetSelectedNodes())
    {
        static_cast<void>(mReroutesOrNull->ClearSelection());
    }
    mHiddenSelection.clear();
    for (NodeView* view : std::as_const(mNodes))
    {
        const bool isSelected = view->IsMovable == true && nodes.contains(view->Id) == true;
        if (isSelected == true && view->Frame->isVisible() == false)
        {
            mHiddenSelection.append(view->Id);
        }
        view->Frame->setSelected(isSelected == true && view->Frame->isVisible() == true);
    }
    updateSelection();
}

void RenderGraphCanvas::SelectAllNodes()
{
    static_cast<void>(mReroutesOrNull->ClearSelection());
    SelectNodes(mNodes.keys());
    notifySelection();
}

void RenderGraphCanvas::notifySelection()
{
    for (EdgeView* edge : std::as_const(mEdges))
    {
        edge->Path->setSelected(false);
        edge->Path->setData(0, false);
        if (edge->IsEditable == true)
        {
            edge->Path->setPen(QPen(GetEdgeColour(), RESTING_EDGE_WIDTH));
        }
    }
    updateConnectionHighlight();
    refreshStageBar();
    Q_EMIT NodesSelected(GetSelectedNodes());
}

void RenderGraphCanvas::RevealNode(const QString& node)
{
    mCommentsOrNull->RevealNode(node);
    for (const NodeView* view : std::as_const(mNodes))
    {
        if (view->Id == node)
        {
            ensureVisible(view->Frame);
            return;
        }
    }
}

void RenderGraphCanvas::ClearDiagnostic()
{
    delete mDiagnosticMarkerOrNull;
    mDiagnosticMarkerOrNull = nullptr;
    mDiagnosticLabelOrNull = nullptr;
    mDiagnosticComparisonOrNull = nullptr;
    mDiagnosticText.clear();
    mDiagnosticLocation = {};
    setAccessibleDescription({});
}

bool RenderGraphCanvas::ShowDiagnostic(const QJsonObject& location,
                                       const QString& description,
                                       bool isWarning,
                                       const QString& comparison)
{
    ClearDiagnostic();
    const bool isOutput = location.value(QStringLiteral("direction")).toString() == QStringLiteral("output");
    const QString port = location.value(QStringLiteral("port")).toString();
    QString owner = location.value(QStringLiteral("node")).toString();
    if (owner.isEmpty() == true && port.isEmpty() == false)
    {
        owner = isOutput == true ? GetOutputsNode() : GetInputNode();
    }
    NodeView* viewOrNull = mNodes.value(owner, nullptr);
    if (viewOrNull == nullptr)
    {
        return false;
    }
    mCommentsOrNull->RevealNode(owner);
    mDiagnosticLocation = location;
    setAccessibleDescription(description);
    mDiagnosticMarkerOrNull = new QGraphicsRectItem(viewOrNull->Frame->rect(), viewOrNull->Frame);
    mDiagnosticMarkerOrNull->setAcceptedMouseButtons(Qt::NoButton);
    const QColor diagnosticColour = (isWarning == true ? GetWarningColour() : GetLinkRejectColour());
    QPen diagnosticPen(diagnosticColour, NODE_BORDER_WIDTH * 2);
    diagnosticPen.setCosmetic(true);
    mDiagnosticMarkerOrNull->setPen(diagnosticPen);
    mDiagnosticMarkerOrNull->setFlag(QGraphicsItem::ItemIgnoresParentOpacity);
    mDiagnosticMarkerOrNull->setToolTip(description.toHtmlEscaped());
    // Exposed outputs are consumers on the left side of the configuration output box.
    const bool isOutputConnector = owner == GetOutputsNode() ? false : isOutput;
    const QGraphicsEllipseItem* connectorOrNull =
        (isOutputConnector == true ? viewOrNull->OutputItems : viewOrNull->InputItems).value(port, nullptr);
    if (connectorOrNull != nullptr)
    {
        QGraphicsEllipseItem* ring = new QGraphicsEllipseItem(
            connectorOrNull->rect().adjusted(-NODE_PADDING, -NODE_PADDING, NODE_PADDING, NODE_PADDING),
            mDiagnosticMarkerOrNull);
        ring->setPos(connectorOrNull->mapToItem(mDiagnosticMarkerOrNull, QPointF()));
        ring->setAcceptedMouseButtons(Qt::NoButton);
        ring->setPen(diagnosticPen);
    }
    QGraphicsSimpleTextItem* label = new QGraphicsSimpleTextItem(mDiagnosticMarkerOrNull);
    mDiagnosticLabelOrNull = label;
    const QString target = port.isEmpty() == false ? port : location.value(QStringLiteral("field")).toString();
    mDiagnosticText = (isWarning == true ? QStringLiteral("Warning: %1") : QStringLiteral("Error: %1"))
                          .arg(target.isEmpty() == true ? owner : target);
    label->setBrush(diagnosticColour);
    label->setPos(NODE_PADDING, viewOrNull->Frame->rect().bottom() + NODE_PADDING);
    label->setToolTip(description.toHtmlEscaped());
    if (comparison.isEmpty() == false)
    {
        mDiagnosticComparisonOrNull = new QGraphicsSimpleTextItem(comparison, mDiagnosticMarkerOrNull);
        mDiagnosticComparisonOrNull->setAcceptedMouseButtons(Qt::NoButton);
        mDiagnosticComparisonOrNull->setBrush(label->brush());
        mDiagnosticComparisonOrNull->setToolTip(description.toHtmlEscaped());
    }
    updateSemanticZoom(true);
    QRectF diagnosticBounds = mDiagnosticMarkerOrNull->sceneBoundingRect().united(label->sceneBoundingRect());
    if (mDiagnosticComparisonOrNull != nullptr && mDiagnosticComparisonOrNull->isVisible() == true)
    {
        diagnosticBounds = diagnosticBounds.united(mDiagnosticComparisonOrNull->sceneBoundingRect());
    }
    ensureVisible(diagnosticBounds);
    return true;
}

QJsonObject RenderGraphCanvas::GetDiagnosticLocation() const
{
    return mDiagnosticLocation;
}

void RenderGraphCanvas::updateSelection()
{
    updateConnectionHighlight();
    updateFramingControls();
    refreshStageBar();
}

void RenderGraphCanvas::rebuildNavigation()
{
    QVector<RenderGraphNavigationNode> nodes;
    for (const NodeView* view : std::as_const(mNodes))
    {
        nodes.append({view->Id, view->Kind, view->IsMovable});
    }
    QVector<RenderGraphNavigationEdge> edges;
    for (const EdgeView* edge : std::as_const(mEdges))
    {
        edges.append({GetEndpointNode(edge->From), GetEndpointNode(edge->To)});
    }
    mNavigation->SetGraph(nodes, edges);
    mNavigation->SetSelection(GetSelectedNodes());
}

void RenderGraphCanvas::updateConnectionHighlight()
{
    const QStringList selected = GetSelectedNodes();
    mNavigation->SetSelection(selected);
    const bool hasTrace = mNavigation->GetTraceDirection() != RenderGraphTraceDirection::None;
    const RenderGraphDependencyTrace& trace = mNavigation->GetTrace();
    const bool hasHoveredPort = hasTrace == false && mHoveredPort.isEmpty() == false;
    // The hovered card focuses its wires like a selected one, so a crowded overview can be read by pointing.
    QStringList focusNodes = selected;
    if (hasTrace == false && hasHoveredPort == false && mHoveredNode.isEmpty() == false &&
        focusNodes.contains(mHoveredNode) == false)
    {
        focusNodes.append(mHoveredNode);
    }
    const bool hasFocus = hasTrace == true || hasHoveredPort == true || focusNodes.isEmpty() == false;
    QSet<QString> connected;
    QSet<QString> highlightedInputs;
    QSet<QString> highlightedOutputs;
    // Hover calls this on every card change: wire counts are built once per Rebuild, not per call.
    if (mWireCounts.isEmpty() == true && mEdges.isEmpty() == false)
    {
        for (const EdgeView* edge : std::as_const(mEdges))
        {
            ++mWireCounts[GetEndpointNode(edge->From)];
            ++mWireCounts[GetEndpointNode(edge->To)];
        }
    }
    const QHash<QString, qsizetype>& wireCounts = mWireCounts;
    const bool isDense = mEdges.size() >= DENSE_GRAPH_EDGE_COUNT;
    const float64 restingOpacity = isDense == false      ? 1
                                   : mIsOverview == true ? OVERVIEW_EDGE_OPACITY
                                                         : DENSE_EDGE_OPACITY;
    const float64 hubOpacity = mIsOverview == true ? OVERVIEW_HUB_EDGE_OPACITY : HUB_EDGE_OPACITY;
    for (qsizetype index = 0; index < mEdges.size(); ++index)
    {
        EdgeView* edge = mEdges.at(index);
        const QString source = GetEndpointNode(edge->From);
        const QString destination = GetEndpointNode(edge->To);
        const bool isHighlighted =
            hasTrace == true         ? trace.Edges.contains(index)
            : hasHoveredPort == true ? (mIsHoveredOutput == true ? edge->From : edge->To) == mHoveredPort
                                     : focusNodes.contains(source) == true || focusNodes.contains(destination) == true;
        const bool isSelected = edge->Path->data(0).toBool();
        if (isHighlighted == true || isSelected == true)
        {
            connected.insert(source);
            connected.insert(destination);
            highlightedOutputs.insert(edge->From);
            highlightedInputs.insert(edge->To);
        }
        const NodeView* destinationOrNull = mNodes.value(destination, nullptr);
        const float64 activityOpacity =
            destinationOrNull == nullptr ? 1
            : mExecutionPlanOrNull->IsEnabled() == true && destinationOrNull->HasPlanActivity == true
                ? destinationOrNull->PlanOpacity
                : destinationOrNull->ActivityOpacity;
        const bool isHubWire =
            wireCounts.value(source) >= HUB_EDGE_COUNT || wireCounts.value(destination) >= HUB_EDGE_COUNT;
        const bool isFocused = isHighlighted == true || isSelected == true;
        const float64 spanOpacity = isDense == true && edge->Span >= LONG_EDGE_SPAN ? LONG_EDGE_OPACITY_SHARE : 1;
        edge->Path->setOpacity(isFocused == true   ? 1
                               : hasFocus == true  ? UNRELATED_EDGE_OPACITY
                               : isHubWire == true ? math::Min(activityOpacity, hubOpacity)
                                                   : math::Min(activityOpacity, restingOpacity * spanOpacity));
        edge->Path->setZValue(isFocused == true ? FOCUSED_EDGE_DEPTH : RESTING_EDGE_DEPTH);
        QPen pen(isFocused == true ? GetSelectionColour() : GetEdgeColour(),
                 isFocused == true ? FOCUSED_EDGE_WIDTH
                 : isDense == true ? DENSE_EDGE_WIDTH
                                   : RESTING_EDGE_WIDTH);
        pen.setCosmetic(true);
        if (edge->IsEditable == false)
        {
            pen.setStyle(Qt::DashLine);
        }
        edge->Path->setPen(pen);
    }
    for (NodeView* view : std::as_const(mNodes))
    {
        const bool isHighlighted = view->Frame->isSelected() == true || connected.contains(view->Id) == true;
        const float64 activityOpacity = mExecutionPlanOrNull->IsEnabled() == true && view->HasPlanActivity == true
                                            ? view->PlanOpacity
                                            : view->ActivityOpacity;
        view->SetOpacity(activityOpacity,
                         hasTrace == true && trace.Nodes.contains(view->Id) == false ? UNRELATED_NODE_OPACITY : 1);
        QPen framePen(isHighlighted == true ? GetSelectionColour() : GetNodeBorder(),
                      isHighlighted == true ? FOCUSED_EDGE_WIDTH : NODE_BORDER_WIDTH);
        if (view->IsUnavailable == true)
        {
            framePen.setStyle(Qt::DashLine);
        }
        view->Frame->setPen(framePen);
        for (bool isOutput : {true, false})
        {
            const QHash<QString, QGraphicsEllipseItem*>& ports =
                isOutput == true ? view->OutputItems : view->InputItems;
            const QSet<QString>& highlighted = isOutput == true ? highlightedOutputs : highlightedInputs;
            for (const QString& port : ports.keys())
            {
                QGraphicsEllipseItem* connector = ports.value(port);
                if (connector == mLinkPortOrNull)
                {
                    continue;
                }
                const QString endpoint = view->Id + QLatin1Char('.') + port;
                const bool isPortHighlighted = highlighted.contains(endpoint) == true ||
                                               (mHoveredPort == endpoint && mIsHoveredOutput == isOutput);
                QPen pen(isPortHighlighted == true ? GetSelectionColour() : GetNodeBorder(),
                         isPortHighlighted == true ? FOCUSED_EDGE_WIDTH : 1);
                pen.setCosmetic(true);
                connector->setPen(pen);
            }
        }
    }
    mCommentsOrNull->RefreshHighlights(
    {
        .Selection = selected,
        .TracedNodes = hasTrace == true ? trace.Nodes : QSet<QString>{},
        .Inputs = highlightedInputs,
        .Outputs = highlightedOutputs,
    });
    mReroutesOrNull->RefreshStyles();
}

QStringList RenderGraphCanvas::GetSelectedNodes() const
{
    QStringList selected;
    for (const NodeView* view : std::as_const(mNodes))
    {
        if (view->IsMovable == true &&
            (view->Frame->isSelected() == true || mHiddenSelection.contains(view->Id) == true))
        {
            selected.append(view->Id);
        }
    }
    selected.sort();
    return selected;
}

void RenderGraphCanvas::BeginDrag(const QStringList& nodes)
{
    mDragNodes.clear();
    mDragOrigins.clear();
    for (const QString& node : nodes)
    {
        const NodeView* viewOrNull = mNodes.value(node, nullptr);
        if (viewOrNull != nullptr && viewOrNull->IsMovable == true)
        {
            mDragNodes.append(node);
            mDragOrigins.insert(node, viewOrNull->Frame->pos());
        }
    }
    mDragOffset = {};
    mIsDragging = mDragNodes.isEmpty() == false;
}

void RenderGraphCanvas::UpdateDrag(QPointF delta)
{
    if (mIsDragging == false)
    {
        return;
    }
    // Positions move live but nothing reaches the document until the gesture ends.
    mDragOffset = delta;
    mStageBar->hide();
    for (const QString& node : std::as_const(mDragNodes))
    {
        const QPointF origin = mDragOrigins.value(node);
        mNodes.value(node)->Frame->setPos(ClampCoordinate(origin.x() + delta.x()),
                                          ClampCoordinate(origin.y() + delta.y()));
    }
    updateEdges();
}

void RenderGraphCanvas::AddLayoutMenu(QMenu& inoutMenu)
{
    QMenu* layout = inoutMenu.addMenu(QStringLiteral("Layout"));
    layout->setObjectName(QStringLiteral("renderGraphLayoutMenu"));
    const qsizetype selectedCount = GetSelectedNodes().size();
    qsizetype authoredCount = 0;
    for (const NodeView* view : std::as_const(mNodes))
    {
        if (view->IsMovable == true)
        {
            ++authoredCount;
        }
    }
    const bool canEdit =
        mFile.isEmpty() == false && mIsDragging == false && mIsBoxSelecting == false && mLinkFrom.isEmpty() == true;
    const auto addAction = [this, layout, canEdit](const QString& label,
                                                   const char* actionName,
                                                   RenderGraphLayoutOperation operation,
                                                   bool hasEnoughNodes,
                                                   bool shouldArrangeAll = false) {
        QAction* action = layout->addAction(label);
        action->setObjectName(QString::fromLatin1(actionName));
        action->setEnabled(canEdit == true && hasEnoughNodes == true);
        connect(action, &QAction::triggered, this, [this, operation, shouldArrangeAll]() {
            static_cast<void>(ApplyLayout(operation, shouldArrangeAll));
        });
    };
    QAction* autoLayout = layout->addAction(QStringLiteral("Auto Layout"));
    autoLayout->setObjectName(QStringLiteral("renderGraphAutoLayoutMenuAction"));
    autoLayout->setShortcut(mAutoLayoutAction->shortcut());
    autoLayout->setEnabled(canEdit == true && authoredCount > 0);
    connect(autoLayout, &QAction::triggered, this, [this]() { static_cast<void>(AutoLayout()); });
    layout->addSeparator();
    addAction(QStringLiteral("Auto-arrange Selection"),
              "renderGraphArrangeSelection",
              RenderGraphLayoutOperation::Arrange,
              selectedCount > 0);
    addAction(QStringLiteral("Auto-arrange All"),
              "renderGraphArrangeAll",
              RenderGraphLayoutOperation::Arrange,
              authoredCount > 0,
              true);
    layout->addSeparator();
    addAction(QStringLiteral("Align Left"),
              "renderGraphAlignLeft",
              RenderGraphLayoutOperation::AlignLeft,
              selectedCount >= 2);
    addAction(QStringLiteral("Align Horizontal Centres"),
              "renderGraphAlignHorizontalCentre",
              RenderGraphLayoutOperation::AlignHorizontalCentre,
              selectedCount >= 2);
    addAction(QStringLiteral("Align Right"),
              "renderGraphAlignRight",
              RenderGraphLayoutOperation::AlignRight,
              selectedCount >= 2);
    addAction(QStringLiteral("Align Top"),
              "renderGraphAlignTop",
              RenderGraphLayoutOperation::AlignTop,
              selectedCount >= 2);
    addAction(QStringLiteral("Align Vertical Centres"),
              "renderGraphAlignVerticalCentre",
              RenderGraphLayoutOperation::AlignVerticalCentre,
              selectedCount >= 2);
    addAction(QStringLiteral("Align Bottom"),
              "renderGraphAlignBottom",
              RenderGraphLayoutOperation::AlignBottom,
              selectedCount >= 2);
    layout->addSeparator();
    addAction(QStringLiteral("Distribute Horizontally"),
              "renderGraphDistributeHorizontal",
              RenderGraphLayoutOperation::DistributeHorizontal,
              selectedCount >= MINIMUM_RENDER_GRAPH_DISTRIBUTION_COUNT);
    addAction(QStringLiteral("Distribute Vertically"),
              "renderGraphDistributeVertical",
              RenderGraphLayoutOperation::DistributeVertical,
              selectedCount >= MINIMUM_RENDER_GRAPH_DISTRIBUTION_COUNT);
    QMenu* groups = inoutMenu.addMenu(QStringLiteral("Groups"));
    groups->setObjectName(QStringLiteral("renderGraphGroupsMenu"));
    QAction* group = groups->addAction(QStringLiteral("Group Selection"));
    group->setObjectName(QStringLiteral("renderGraphGroupSelection"));
    group->setShortcut(QKeySequence(QStringLiteral("Ctrl+G")));
    group->setEnabled(canEdit == true && selectedCount > 0);
    connect(group, &QAction::triggered, this, [this]() { static_cast<void>(mCommentsOrNull->GroupSelection()); });
    QAction* collapseAll = groups->addAction(QStringLiteral("Collapse All Groups"));
    collapseAll->setObjectName(QStringLiteral("renderGraphCollapseGroups"));
    collapseAll->setEnabled(canEdit == true && mCommentsOrNull->HasFrames() == true);
    connect(collapseAll, &QAction::triggered, this, [this]() {
        static_cast<void>(mCommentsOrNull->SetAllCollapsed(true));
    });
    QAction* expandAll = groups->addAction(QStringLiteral("Expand All Groups"));
    expandAll->setObjectName(QStringLiteral("renderGraphExpandGroups"));
    expandAll->setEnabled(canEdit == true && mCommentsOrNull->HasFrames() == true);
    connect(expandAll, &QAction::triggered, this, [this]() {
        static_cast<void>(mCommentsOrNull->SetAllCollapsed(false));
    });
}

bool RenderGraphCanvas::ApplyLayout(RenderGraphLayoutOperation operation, bool shouldArrangeAll)
{
    if (mIsDragging == true || mLinkFrom.isEmpty() == false || mIsBoxSelecting == true ||
        (shouldArrangeAll == true && operation != RenderGraphLayoutOperation::Arrange))
    {
        return false;
    }
    const QStringList selected = GetSelectedNodes();
    QVector<RenderGraphLayoutNode> nodes;
    for (const NodeView* view : std::as_const(mNodes))
    {
        if (view->IsMovable == true && (shouldArrangeAll == true || selected.contains(view->Id) == true))
        {
            nodes.append({view->Id, QRectF(view->Frame->pos(), view->Frame->rect().size())});
        }
    }
    QVector<RenderGraphLayoutEdge> edges;
    for (const EdgeView* edge : std::as_const(mEdges))
    {
        edges.append({GetEndpointNode(edge->From), GetEndpointNode(edge->To)});
    }
    QVector<RenderGraphNodePosition> positions;
    if (ComputeRenderGraphLayout(nodes, edges, operation, positions) == false)
    {
        Q_EMIT LayoutRejected(
            QStringLiteral("Select enough authored nodes with valid card bounds; the resulting layout "
                           "must fit within the saved coordinate limits."));
        return false;
    }
    const QJsonArray saved =
        configuration().value(QStringLiteral("layout")).toObject().value(QStringLiteral("positions")).toArray();
    QVector<RenderGraphNodePosition> changed;
    for (const RenderGraphNodePosition& position : std::as_const(positions))
    {
        bool isSaved = false;
        for (const QJsonValueConstRef value : saved)
        {
            const QJsonObject record = value.toObject();
            if (record.value(QStringLiteral("node")).toString() == position.Node &&
                record.value(QStringLiteral("x")).toInt() == position.X &&
                record.value(QStringLiteral("y")).toInt() == position.Y)
            {
                isSaved = true;
                break;
            }
        }
        if (isSaved == false)
        {
            changed.append(position);
        }
    }
    if (changed.isEmpty() == false)
    {
        appendUnsavedPositions(changed);
    }
    // With groups, they are refitted around their cards in the same edit; otherwise only the cards move.
    const bool hasPublishedGroups = operation == RenderGraphLayoutOperation::Arrange && changed.isEmpty() == false &&
                                    mCommentsOrNull->PublishArrangement(changed) == true;
    if (hasPublishedGroups == false && changed.isEmpty() == false)
    {
        Q_EMIT MoveRequested(changed);
    }
    if (operation == RenderGraphLayoutOperation::Arrange)
    {
        QRectF bounds;
        for (const RenderGraphLayoutNode& node : std::as_const(nodes))
        {
            const NodeView* viewOrNull = mNodes.value(node.Identity, nullptr);
            if (viewOrNull != nullptr)
            {
                bounds = bounds.united(QRectF(viewOrNull->Frame->pos(), viewOrNull->Frame->rect().size()));
            }
        }
        fitBounds(bounds, true);
    }
    return true;
}

void RenderGraphCanvas::settleAuthoredCards(const QHash<QString, QPointF>& authored)
{
    mNudgedCardCount = 0;
    const QString key = mDocument.GetPackageRoot() + QLatin1Char('|') + mFile + QLatin1Char('#') + mConfiguration;
    if (mNudgeKey != key)
    {
        // First time this configuration is shown: move only cards that touch, keep their order, and remember
        // how far, so later rebuilds (every edit rebuilds) do not make cards slide again.
        mNudgeKey = key;
        mNudges.clear();
        QVector<const NodeView*> cards;
        QVector<QRectF> fixedCards;
        for (const NodeView* view : std::as_const(mNodes))
        {
            if (view->IsMovable == true && authored.contains(view->Id) == true)
            {
                cards.append(view);
            }
            else if (view->IsMovable == false)
            {
                fixedCards.append(view->Frame->sceneBoundingRect());
            }
        }
        // Reading order: the card nearer the top keeps its place and the one below it makes way.
        foundation::Sort(cards.data(),
                         static_cast<usize>(cards.size()),
                         [](const NodeView* left, const NodeView* right) {
                             const QPointF leftPosition = left->Frame->pos();
                             const QPointF rightPosition = right->Frame->pos();
                             if (leftPosition.y() != rightPosition.y())
                             {
                                 return leftPosition.y() < rightPosition.y();
                             }
                             return leftPosition.x() != rightPosition.x() ? leftPosition.x() < rightPosition.x()
                                                                          : left->Id < right->Id;
                         });
        QVector<QRectF> bounds;
        for (const NodeView* view : std::as_const(cards))
        {
            bounds.append(view->Frame->sceneBoundingRect());
        }
        const QVector<QRectF> original = bounds;
        ResolveRenderGraphOverlaps(fixedCards, AUTHORED_CARD_MINIMUM_GAP, bounds);
        for (qsizetype index = 0; index < cards.size(); ++index)
        {
            const QPointF offset = bounds.at(index).topLeft() - original.at(index).topLeft();
            if (offset.isNull() == false)
            {
                mNudges.insert(cards.at(index)->Id, {cards.at(index)->Frame->pos(), offset});
            }
        }
    }
    for (QHash<QString, DisplayNudge>::const_iterator iterator = mNudges.cbegin(); iterator != mNudges.cend();
         ++iterator)
    {
        NodeView* viewOrNull = mNodes.value(iterator.key(), nullptr);
        if (viewOrNull != nullptr && authored.contains(iterator.key()) == true &&
            viewOrNull->Frame->pos() == iterator.value().SavedPosition)
        {
            viewOrNull->Frame->setPos(iterator.value().SavedPosition + iterator.value().Offset);
            ++mNudgedCardCount;
        }
    }
}

void RenderGraphCanvas::placeDisplayCards(const QSet<QString>& savedCards)
{
    QVector<RenderGraphLayoutWire> wires;
    for (const EdgeView* edge : std::as_const(mEdges))
    {
        const NodeView* sourceOrNull = mNodes.value(GetEndpointNode(edge->From), nullptr);
        const NodeView* destinationOrNull = mNodes.value(GetEndpointNode(edge->To), nullptr);
        const QPointF from = GetPortPosition(edge->From, true);
        const QPointF to = GetPortPosition(edge->To, false);
        if (sourceOrNull != nullptr && destinationOrNull != nullptr && from.isNull() == false && to.isNull() == false)
        {
            wires.append(
            {
                .Source = sourceOrNull->Id,
                .Destination = destinationOrNull->Id,
                .SourceY = from.y() - sourceOrNull->Frame->pos().y(),
                .DestinationY = to.y() - destinationOrNull->Frame->pos().y(),
            });
        }
    }
    // Display-only placement can land on a card the author placed, or on an interface box; keep every card legible.
    // The author's cards and the interface boxes stay where they are; the rest make way for them.
    const auto settle = [&](QHash<QString, QPointF>& inoutTopLefts) {
        QVector<QRectF> fixedCards;
        QVector<const NodeView*> movable;
        for (const NodeView* view : std::as_const(mNodes))
        {
            if (inoutTopLefts.contains(view->Id) == true)
            {
                movable.append(view);
            }
            else
            {
                fixedCards.append(view->Frame->sceneBoundingRect());
            }
        }
        foundation::Sort(movable.data(),
                         static_cast<usize>(movable.size()),
                         [&inoutTopLefts](const NodeView* left, const NodeView* right) {
                             const QPointF leftPosition = inoutTopLefts.value(left->Id);
                             const QPointF rightPosition = inoutTopLefts.value(right->Id);
                             if (leftPosition.x() != rightPosition.x())
                             {
                                 return leftPosition.x() < rightPosition.x();
                             }
                             return leftPosition.y() != rightPosition.y() ? leftPosition.y() < rightPosition.y()
                                                                          : left->Id < right->Id;
                         });
        // Thanks to The Qt Company, "QGraphicsRectItem Class", Detailed Description:
        // https://doc.qt.io/qt-6.8/qgraphicsrectitem.html#details
        // Bounds include the pen; apply the resolved offset rather than using bounds as the item's origin.
        QVector<QRectF> movableCards;
        for (const NodeView* view : std::as_const(movable))
        {
            movableCards.append(
                view->Frame->sceneBoundingRect().translated(inoutTopLefts.value(view->Id) - view->Frame->pos()));
        }
        const QVector<QRectF> proposed = movableCards;
        ResolveRenderGraphOverlaps(fixedCards, NODE_ROW_GAP, movableCards);
        for (qsizetype index = 0; index < movable.size(); ++index)
        {
            inoutTopLefts[movable.at(index)->Id] += movableCards.at(index).topLeft() - proposed.at(index).topLeft();
        }
    };
    QHash<QString, QPointF> columns;
    QVector<RenderGraphLayoutNode> cards;
    for (const NodeView* view : std::as_const(mNodes))
    {
        if (view->IsMovable == true)
        {
            cards.append({view->Id, QRectF(view->Frame->pos(), view->Frame->rect().size())});
            if (savedCards.contains(view->Id) == false)
            {
                columns.insert(view->Id, view->Frame->pos());
            }
        }
    }
    if (columns.isEmpty() == true)
    {
        return;
    }
    settle(columns);
    // Unsaved cards start in dependency columns in file order; the layered or anchored placement replaces that
    // only when it draws fewer crossings (or as many, with shorter wires), so a graph never reads worse than before.
    PlaceUnsavedRenderGraphCards(wires, savedCards, COLUMN_SPACING, cards);
    QHash<QString, QPointF> placed;
    for (const RenderGraphLayoutNode& card : std::as_const(cards))
    {
        if (columns.contains(card.Identity) == true)
        {
            placed.insert(card.Identity, card.Bounds.topLeft());
        }
    }
    settle(placed);
    const RenderGraphWireMeasure columnMeasure = MeasureWires(columns);
    const RenderGraphWireMeasure placedMeasure = MeasureWires(placed);
    const bool isPlacedBetter =
        placedMeasure.Crossings < columnMeasure.Crossings ||
        (placedMeasure.Crossings == columnMeasure.Crossings && placedMeasure.TotalLength < columnMeasure.TotalLength);
    const QHash<QString, QPointF>& chosen = isPlacedBetter == true ? placed : columns;
    for (QHash<QString, QPointF>::const_iterator iterator = chosen.cbegin(); iterator != chosen.cend(); ++iterator)
    {
        mNodes.value(iterator.key())->Frame->setPos(iterator.value());
    }
}

RenderGraphWireMeasure RenderGraphCanvas::MeasureWires(const QHash<QString, QPointF>& movedCards) const
{
    const auto locate = [&](const QString& endpoint, bool isOutput) {
        const QPointF port = GetPortPosition(endpoint, isOutput);
        const QString node = GetEndpointNode(endpoint);
        const NodeView* viewOrNull = mNodes.value(node, nullptr);
        if (port.isNull() == true || viewOrNull == nullptr || movedCards.contains(node) == false)
        {
            return port;
        }
        return port + movedCards.value(node) - viewOrNull->Frame->pos();
    };
    QVector<QLineF> wires;
    for (const EdgeView* edge : std::as_const(mEdges))
    {
        const QPointF from = locate(edge->From, true);
        const QPointF to = locate(edge->To, false);
        if (from.isNull() == false && to.isNull() == false)
        {
            wires.append(QLineF(from, to));
        }
    }
    return MeasureRenderGraphWires(wires);
}

bool RenderGraphCanvas::IsTidySuggested() const
{
    return mTidyNotice->isVisibleTo(this) == true;
}

void RenderGraphCanvas::refreshTidySuggestion()
{
    mTidyNotice->hide();
    if (mFile.isEmpty() == true || mDismissedTidyLayouts.contains(mFile + QLatin1Char('#') + mConfiguration) == true ||
        configuration()
                .value(QStringLiteral("layout"))
                .toObject()
                .value(QStringLiteral("positions"))
                .toArray()
                .isEmpty() == true)
    {
        return;
    }
    // Card colours follow the theme at each rebuild; the notice matches them.
    const auto showNotice = [this](const QString& text) {
        mTidyNoticeText->setText(text);
        QPalette palette = mTidyNotice->palette();
        palette.setColor(QPalette::Window, GetNodeBackground());
        palette.setColor(QPalette::WindowText, GetLabelColour());
        mTidyNotice->setPalette(palette);
        mTidyNotice->show();
        placeTidyNotice();
    };
    if (mNudgedCardCount > 0)
    {
        showNotice(
            QStringLiteral("%1 overlapping %2 shown moved apart; your saved positions are unchanged. Tidy layout "
                           "saves a clean arrangement and you can undo it.")
                .arg(mNudgedCardCount)
                .arg(mNudgedCardCount == 1 ? QStringLiteral("card is") : QStringLiteral("cards are")));
        return;
    }
    QVector<RenderGraphLayoutNode> cards;
    for (const NodeView* view : std::as_const(mNodes))
    {
        if (view->Frame->isVisible() == false)
        {
            // A collapsed stage hides cards behind its proxy; the straight-wire picture would not match the eye.
            return;
        }
        if (view->IsMovable == true)
        {
            cards.append({view->Id, QRectF(view->Frame->pos(), view->Frame->rect().size())});
        }
    }
    const RenderGraphWireMeasure current = MeasureWires();
    if (current.Crossings < TIDY_MINIMUM_CROSSINGS)
    {
        return;
    }
    QVector<RenderGraphLayoutEdge> edges;
    for (const EdgeView* edge : std::as_const(mEdges))
    {
        edges.append({GetEndpointNode(edge->From), GetEndpointNode(edge->To)});
    }
    QVector<RenderGraphNodePosition> positions;
    if (ComputeRenderGraphLayout(cards, edges, RenderGraphLayoutOperation::Arrange, positions) == false)
    {
        return;
    }
    QHash<QString, QPointF> moved;
    for (const RenderGraphNodePosition& position : std::as_const(positions))
    {
        moved.insert(position.Node, QPointF(position.X, position.Y));
    }
    const RenderGraphWireMeasure tidied = MeasureWires(moved);
    if (static_cast<float64>(tidied.Crossings) > static_cast<float64>(current.Crossings) * TIDY_REMAINING_SHARE)
    {
        return;
    }
    showNotice(QStringLiteral("Wires cross %1 times in this layout. Tidy layout brings that down to %2; "
                              "you can undo it.")
                   .arg(current.Crossings)
                   .arg(tidied.Crossings));
}

void RenderGraphCanvas::appendUnsavedPositions(QVector<RenderGraphNodePosition>& inoutPositions) const
{
    QSet<QString> listed;
    for (const QJsonValueConstRef value :
         configuration().value(QStringLiteral("layout")).toObject().value(QStringLiteral("positions")).toArray())
    {
        listed.insert(value.toObject().value(QStringLiteral("node")).toString());
    }
    for (const RenderGraphNodePosition& position : std::as_const(inoutPositions))
    {
        listed.insert(position.Node);
    }
    QVector<RenderGraphNodePosition> unsaved;
    for (const NodeView* view : std::as_const(mNodes))
    {
        if (view->IsMovable == true && listed.contains(view->Id) == false)
        {
            const QPointF position = view->Frame->pos();
            unsaved.append({view->Id, ClampCoordinate(position.x()), ClampCoordinate(position.y())});
        }
    }
    // Hash order is arbitrary; the saved list is ordered by node ID so the same move always writes the same file.
    std::sort(unsaved.begin(),
              unsaved.end(),
              [](const RenderGraphNodePosition& left, const RenderGraphNodePosition& right) {
                  return left.Node < right.Node;
              });
    inoutPositions.append(unsaved);
}

void RenderGraphCanvas::EndDrag()
{
    if (mIsDragging == false)
    {
        return;
    }
    mIsDragging = false;
    placeStageBar();
    QVector<RenderGraphNodePosition> positions;
    for (const QString& node : std::as_const(mDragNodes))
    {
        const QPointF position = mNodes.value(node)->Frame->pos();
        if (position != mDragOrigins.value(node))
        {
            positions.append({node, ClampCoordinate(position.x()), ClampCoordinate(position.y())});
        }
    }
    mDragNodes.clear();
    mDragOrigins.clear();
    if (positions.isEmpty() == false)
    {
        appendUnsavedPositions(positions);
        Q_EMIT MoveRequested(positions);
    }
}

bool RenderGraphCanvas::RequestLink(const QString& from, const QString& to, bool shouldReplaceExisting)
{
    const RenderGraphLinkCheck check =
        CheckRenderGraphLink(mDocument, mFile, mConfiguration, from, to, shouldReplaceExisting);
    if (check.IsLegal() == false)
    {
        Q_EMIT LinkRejected(QStringLiteral("%1: %2").arg(check.Code, check.Reason));
        return false;
    }
    ShowNavigationProblem({});
    if (shouldReplaceExisting == true)
    {
        Q_EMIT ReplaceConnectionRequested(from, to);
    }
    else
    {
        Q_EMIT ConnectRequested(from, to);
    }
    return true;
}

bool RenderGraphCanvas::RequestBodyLink(const QString& from, const QString& node)
{
    const QString input = findFreeInput(from, node);
    if (input.isEmpty() == false)
    {
        return RequestLink(from, input, false);
    }
    return RequestNewInputLink(from, node);
}

bool RenderGraphCanvas::RequestNewInputLink(const QString& from, const QString& node)
{
    const RenderGraphNewInputPlan plan = PlanRenderGraphNewInput(mDocument, mFile, mConfiguration, from, node);
    if (plan.IsLegal() == false)
    {
        Q_EMIT LinkRejected(DescribeRenderGraphNewInput(plan, from));
        return false;
    }
    ShowNavigationProblem({});
    Q_EMIT ConnectNewInputRequested(from, node);
    return true;
}

bool RenderGraphCanvas::ActivateNode(const QString& node)
{
    if (node == GetInputNode() || node == GetOutputsNode())
    {
        Q_EMIT InterfaceEditRequested();
        return true;
    }
    const QJsonObject record = FindNode(configuration(), node);
    if (record.isEmpty() == true)
    {
        return false;
    }
    if (record.value(QStringLiteral("kind")).toString() != QStringLiteral("Subgraph"))
    {
        Q_EMIT NodeDetailsRequested(node);
        return true;
    }
    Q_EMIT SubgraphActivated(record.value(QStringLiteral("asset")).toString(),
                             record.value(QStringLiteral("configuration")).toString(),
                             node);
    return true;
}

QPointF RenderGraphCanvas::GetNewNodePosition(const QJsonObject& node,
                                              const QString& from,
                                              const QString& input,
                                              QPointF inputPosition) const
{
    const QString identity = node.value(QStringLiteral("id")).toString();
    QJsonObject record = configuration();
    QJsonArray nodes = record.value(QStringLiteral("nodes")).toArray();
    nodes.append(node);
    record.insert(QStringLiteral("nodes"), nodes);
    QJsonArray edges = record.value(QStringLiteral("edges")).toArray();
    edges.append(
        QJsonObject{{QStringLiteral("from"), from}, {QStringLiteral("to"), identity + QLatin1Char('.') + input}});
    record.insert(QStringLiteral("edges"), edges);
    RenderGraphNodePorts ports;
    if (GetRenderGraphNodePorts(mDocument, node, ports) == false)
    {
        return inputPosition;
    }
    if (IsSceneBundleExpanded(identity) == false)
    {
        HideUnusedSceneMembers(record, node, ports);
    }
    for (qsizetype row = 0; row < ports.Inputs.size(); ++row)
    {
        if (ports.Inputs.at(row).Id == input)
        {
            // Matches addPort in Rebuild: inputs sit on the left edge, centred in their row.
            return inputPosition - QPointF(0, HEADER_HEIGHT + (static_cast<float64>(row) + 0.5) * PORT_SPACING);
        }
    }
    return inputPosition;
}

QString RenderGraphCanvas::nodeAt(QPointF position) const
{
    for (const NodeView* view : std::as_const(mNodes))
    {
        if (view->Frame->isVisible() == true && view->Frame->sceneBoundingRect().contains(position) == true)
        {
            return view->Id;
        }
    }
    return {};
}

QString RenderGraphCanvas::portAt(QPointF position, bool& outIsOutput) const
{
    QString boundary = mCommentsOrNull->GetPortAt(position, outIsOutput);
    if (boundary.isEmpty() == false)
    {
        return boundary;
    }
    for (const NodeView* view : std::as_const(mNodes))
    {
        if (view->Frame->isVisible() == false)
        {
            continue;
        }
        for (const bool isOutput : {true, false})
        {
            const QHash<QString, QGraphicsEllipseItem*>& items =
                isOutput == true ? view->OutputItems : view->InputItems;
            for (QHash<QString, QGraphicsEllipseItem*>::const_iterator item = items.constBegin();
                 item != items.constEnd();
                 ++item)
            {
                const QPointF center = item.value()->mapToScene(item.value()->rect().center());
                const QPointF offset = center - position;
                if (offset.x() * offset.x() + offset.y() * offset.y() <= PORT_HIT_RADIUS * PORT_HIT_RADIUS)
                {
                    outIsOutput = isOutput;
                    return view->Id + QLatin1Char('.') + item.key();
                }
            }
        }
    }
    return {};
}

QString RenderGraphCanvas::edgeAt(QPointF position, QString& outTo) const
{
    QPainterPathStroker stroker;
    stroker.setWidth(EDGE_HIT_WIDTH);
    for (const EdgeView* edge : std::as_const(mEdges))
    {
        if (edge->Path->isVisible() == true && edge->IsEditable == true &&
            stroker.createStroke(edge->Path->path()).contains(position) == true)
        {
            outTo = edge->To;
            return edge->From;
        }
    }
    return {};
}

void RenderGraphCanvas::clearLinkTarget()
{
    delete mDisplacedWireOrNull;
    mDisplacedWireOrNull = nullptr;
    delete mLinkNewInputOrNull;
    mLinkNewInputOrNull = nullptr;
    mLinkEndpoint.clear();
    mLinkNode.clear();
    mLinkBodyInput.clear();
    if (mLinkPortOrNull != nullptr)
    {
        mLinkPortOrNull->setPen(QPen(GetNodeBorder(), 1));
        mLinkPortOrNull->setToolTip(mLinkPortTooltip);
        mLinkPortOrNull = nullptr;
    }
}

void RenderGraphCanvas::hideLinkFeedback()
{
    if (mLinkPreviewOrNull != nullptr)
    {
        clearLinkTarget();
        mLinkHintOrNull->hide();
        mLinkPreviewOrNull->hide();
    }
}

void RenderGraphCanvas::cancelLink()
{
    clearLinkTarget();
    if (mLinkHintOrNull != nullptr)
    {
        delete mLinkHintOrNull;
        mLinkHintOrNull = nullptr;
    }
    mLinkFrom.clear();
    if (mLinkPreviewOrNull != nullptr)
    {
        mScene->removeItem(mLinkPreviewOrNull);
        delete mLinkPreviewOrNull;
        mLinkPreviewOrNull = nullptr;
    }
}

void RenderGraphCanvas::RevealPort(const QString& endpoint, bool isOutput)
{
    centerOn(GetPortPosition(endpoint, isOutput));
    mHoveredPort = endpoint;
    mIsHoveredOutput = isOutput;
    mHoveredNode.clear();
    updateConnectionHighlight();
}

QString RenderGraphCanvas::FindNodeAt(QPoint position) const
{
    return nodeAt(mapToScene(position));
}

void RenderGraphCanvas::contextMenuEvent(QContextMenuEvent* event)
{
    const QStringList selection = GetSelectedNodes();
    if (event->reason() == QContextMenuEvent::Keyboard && selection.size() == 1 &&
        FindNode(configuration(), selection.constFirst()).isEmpty() == false)
    {
        // The menu key opens the selected node's menu beside it, so its actions need no pointer.
        const NodeView* viewOrNull = mNodes.value(selection.constFirst(), nullptr);
        const QPoint corner = viewOrNull == nullptr ? viewport()->rect().center()
                                                    : mapFromScene(viewOrNull->Frame->sceneBoundingRect().center());
        Q_EMIT ContextMenuRequested(selection.constFirst(), viewport()->mapToGlobal(corner));
        event->accept();
        return;
    }
    const QPointF position = mapToScene(event->pos());
    bool isOutput = false;
    const QString port = portAt(position, isOutput);
    const QString node = nodeAt(position);
    if (node.isEmpty() == true && port.isEmpty() == true &&
        mReroutesOrNull->ShowContextMenu(position, event->globalPos()) == true)
    {
        event->accept();
        return;
    }
    if (node.isEmpty() == true && port.isEmpty() == true &&
        mCommentsOrNull->ShowContextMenu(position, event->globalPos()) == true)
    {
        event->accept();
        return;
    }
    QString to;
    const QString from = node.isEmpty() == true ? edgeAt(position, to) : QString();
    if (port.isEmpty() == false || from.isEmpty() == false)
    {
        QMenu menu(this);
        menu.setObjectName(QStringLiteral("renderGraphConnectionMenu"));
        const QString inspectedEndpoint = port.isEmpty() == false ? port : from;
        const bool isInspectedOutput = port.isEmpty() == false ? isOutput : true;
        const QString inspectedFile = mFile;
        const QString inspectedConfiguration = mConfiguration;
        const uint64 inspectedRevision = GetDocumentRevision();
        const QVector<RenderGraphHistoryLocation> inspectedPath = mHistoryOrNull->GetPath();
        if (port.isEmpty() == false)
        {
            const QString owner = GetEndpointNode(port);
            for (const RenderGraphNodeStage& stage : ListRenderGraphNodeStages(mDocument, mFile, mConfiguration, owner))
            {
                if ((stage.Stage != QStringLiteral("compute") && stage.Stage != QStringLiteral("ray_generation")) ||
                    stage.Problem.isEmpty() == false)
                {
                    continue;
                }
                QAction* reveal = menu.addAction(QStringLiteral("Reveal Binding · %1").arg(stage.Label));
                reveal->setObjectName(QStringLiteral("renderGraphRevealBinding"));
                connect(reveal,
                        &QAction::triggered,
                        this,
                        [this,
                         port,
                         isOutput,
                         slot = stage.Slot,
                         inspectedFile,
                         inspectedConfiguration,
                         inspectedRevision,
                         inspectedPath]() {
                            if (mFile != inspectedFile || mConfiguration != inspectedConfiguration ||
                                GetDocumentRevision() != inspectedRevision ||
                                AreRenderGraphResourcePathsEqual(inspectedPath, mHistoryOrNull->GetPath()) == false)
                            {
                                ShowNavigationProblem(QStringLiteral("The pass changed. Open the port menu again."));
                                return;
                            }
                            Q_EMIT ShaderBindingRequested(port, isOutput, slot);
                        });
            }
        }
        QAction* inspect = menu.addAction(QStringLiteral("Inspect Resource"));
        inspect->setObjectName(QStringLiteral("renderGraphInspectResource"));
        connect(inspect,
                &QAction::triggered,
                this,
                [this,
                 inspectedEndpoint,
                 isInspectedOutput,
                 inspectedFile,
                 inspectedConfiguration,
                 inspectedRevision,
                 inspectedPath]() {
                    if (mFile == inspectedFile && mConfiguration == inspectedConfiguration &&
                        GetDocumentRevision() == inspectedRevision &&
                        AreRenderGraphResourcePathsEqual(inspectedPath, mHistoryOrNull->GetPath()) == true)
                    {
                        Q_EMIT ResourceInspectionRequested(inspectedEndpoint, isInspectedOutput);
                    }
                });
        menu.addSeparator();
        if (port.isEmpty() == true && from.isEmpty() == false)
        {
            const int32 segment = findRerouteSegment(from, to, position);
            const uint64 revision = GetDocumentRevision();
            const QString file = mFile;
            const QString configuration = mConfiguration;
            QAction* add = menu.addAction(QStringLiteral("Add Reroute Point"));
            add->setObjectName(QStringLiteral("renderGraphAddReroute"));
            add->setEnabled(IsWireCollapsed(from, to) == false);
            connect(add,
                    &QAction::triggered,
                    this,
                    [this, from, to, segment, position, revision, file, configuration]() {
                        if (revision == GetDocumentRevision() && file == mFile && configuration == mConfiguration)
                        {
                            mReroutesOrNull->AddPoint(from, to, segment, position);
                        }
                    });
            menu.addSeparator();
        }
        // Copy endpoints before executing: an edit can rebuild and delete every EdgeView.
        for (const EdgeView* edge : std::as_const(mEdges))
        {
            if (edge->IsEditable == true &&
                ((port.isEmpty() == false && (isOutput == true ? edge->From == port : edge->To == port)) ||
                 (from.isEmpty() == false && edge->From == from && edge->To == to)))
            {
                const QString source = edge->From;
                const QString destination = edge->To;
                QAction* disconnect = menu.addAction(QStringLiteral("Disconnect %1 → %2").arg(source, destination));
                disconnect->setObjectName(QStringLiteral("renderGraphDisconnectAction"));
                connect(disconnect, &QAction::triggered, this, [this, source, destination]() {
                    Q_EMIT DisconnectRequested(source, destination);
                });
            }
        }
        if (port.isEmpty() == false)
        {
            QMenu* connections =
                menu.addMenu(isOutput == true ? QStringLiteral("Connect to") : QStringLiteral("Connect from"));
            connections->setObjectName(QStringLiteral("renderGraphConnectPortMenu"));
            for (const NodeView* view : std::as_const(mNodes))
            {
                const QVector<RenderGraphPort>& candidates =
                    isOutput == true ? view->Ports.Inputs : view->Ports.Outputs;
                for (const RenderGraphPort& candidate : candidates)
                {
                    const QString endpoint = view->Id + QLatin1Char('.') + candidate.Id;
                    const QString source = isOutput == true ? port : endpoint;
                    const QString destination = isOutput == true ? endpoint : port;
                    if (CheckRenderGraphLink(mDocument, mFile, mConfiguration, source, destination, true).IsLegal() ==
                        true)
                    {
                        QAction* action = connections->addAction(endpoint);
                        action->setData(endpoint);
                        connect(action, &QAction::triggered, this, [this, source, destination]() {
                            static_cast<void>(RequestLink(source, destination, true));
                        });
                    }
                }
            }
            connections->setEnabled(connections->isEmpty() == false);
            if (isOutput == true)
            {
                // The menu path to a body drop's new input, so the canvas offers it without a drag.
                QMenu* newInputs = menu.addMenu(QStringLiteral("Connect to New Input"));
                newInputs->setObjectName(QStringLiteral("renderGraphConnectNewInputMenu"));
                QStringList targets = mNodes.keys();
                foundation::Sort(targets.data(),
                                 static_cast<usize>(targets.size()),
                                 [](const QString& left, const QString& right) { return left < right; });
                for (const QString& target : std::as_const(targets))
                {
                    if (target == GetEndpointNode(port))
                    {
                        continue;
                    }
                    const RenderGraphNewInputPlan plan =
                        PlanRenderGraphNewInput(mDocument, mFile, mConfiguration, port, target);
                    if (plan.IsLegal() == true)
                    {
                        QAction* action = newInputs->addAction(QStringLiteral("%1 (new %2)").arg(plan.To, plan.Type));
                        action->setData(plan.To);
                        action->setToolTip(DescribeRenderGraphNewInput(plan, port));
                        connect(action, &QAction::triggered, this, [this, port, target]() {
                            static_cast<void>(RequestNewInputLink(port, target));
                        });
                    }
                }
                newInputs->setEnabled(newInputs->isEmpty() == false);
            }
        }
        if (menu.isEmpty() == true)
        {
            QAction* empty = menu.addAction(QStringLiteral("No connections"));
            empty->setEnabled(false);
        }
        menu.exec(event->globalPos());
        event->accept();
        return;
    }
    const bool isAuthoredNode = FindNode(configuration(), node).isEmpty() == false;
    if (isAuthoredNode == true && GetSelectedNodes().contains(node) == false)
    {
        SelectNode(node);
        notifySelection();
    }
    Q_EMIT ContextMenuRequested(isAuthoredNode == true ? node : QString(), event->globalPos());
    event->accept();
}

void RenderGraphCanvas::mousePressEvent(QMouseEvent* event)
{
    setFocus(Qt::MouseFocusReason);
    if (event->button() == Qt::MiddleButton || (event->button() == Qt::LeftButton && mIsSpacePressed == true))
    {
        mIsPanning = true;
        mPanPosition = event->position().toPoint();
        setCursor(Qt::ClosedHandCursor);
        event->accept();
        return;
    }
    if (event->button() == Qt::RightButton)
    {
        event->accept();
        return;
    }
    if (event->button() != Qt::LeftButton)
    {
        QGraphicsView::mousePressEvent(event);
        return;
    }
    const QPointF position = mapToScene(event->position().toPoint());
    mPressPosition = position;
    bool isOutput = false;
    const QString port = portAt(position, isOutput);
    if (port.isEmpty() == false && isOutput == true)
    {
        static_cast<void>(mReroutesOrNull->ClearSelection());
        ShowNavigationProblem({});
        mLinkFrom = port;
        mLinkPointer = event->position().toPoint();
        mLinkPreviewOrNull =
            mScene->addPath(MakeCurve(position, position), QPen(GetSelectionColour(), 2, Qt::DashLine));
        mLinkHintOrNull = new LinkHintItem;
        mScene->addItem(mLinkHintOrNull);
        mLinkHintOrNull->setData(0, QStringLiteral("#link-feedback"));
        mLinkHintOrNull->setTextWidth(LINK_HINT_WIDTH);
        mLinkHintOrNull->setZValue(2);
        mLinkHintOrNull->setAcceptedMouseButtons(Qt::NoButton);
        updateLinkFeedback(position);
        event->accept();
        return;
    }
    const QString node = nodeAt(position);
    if (node.isEmpty() == false)
    {
        static_cast<void>(mReroutesOrNull->ClearSelection());
        NodeView* view = mNodes.value(node);
        if (event->modifiers().testFlag(Qt::ControlModifier) == true)
        {
            view->Frame->setSelected(view->Frame->isSelected() == false);
            updateSelection();
        }
        else if (event->modifiers().testFlag(Qt::ShiftModifier) == true)
        {
            view->Frame->setSelected(true);
            updateSelection();
        }
        else if (view->Frame->isSelected() == false)
        {
            SelectNode(node);
        }
        notifySelection();
        if (GetSelectedNodes().contains(node) == true)
        {
            Q_EMIT NodeSelected(node);
        }
        BeginDrag(GetSelectedNodes());
        event->accept();
        return;
    }
    if (port.isEmpty() == true && mReroutesOrNull->BeginGesture(position) == true)
    {
        event->accept();
        return;
    }
    static_cast<void>(mReroutesOrNull->ClearSelection());
    if (mCommentsOrNull->BeginGesture(position) == true)
    {
        event->accept();
        return;
    }
    QString to;
    const QString from = edgeAt(position, to);
    for (EdgeView* edge : std::as_const(mEdges))
    {
        const bool isSelected = edge->From == from && edge->To == to && from.isEmpty() == false;
        edge->Path->setSelected(isSelected);
        if (edge->IsEditable == true)
        {
            edge->Path->setPen(QPen(isSelected == true ? GetSelectionColour() : GetEdgeColour(), 2));
        }
        edge->Path->setData(0, isSelected);
    }
    updateConnectionHighlight();
    if (from.isEmpty() == true)
    {
        mSelectionBeforeBox = event->modifiers().testFlag(Qt::ShiftModifier) == true ||
                                      event->modifiers().testFlag(Qt::ControlModifier) == true
                                  ? GetSelectedNodes()
                                  : QStringList{};
        mSelectionStart = event->position().toPoint();
        mIsBoxSelecting = true;
        SelectNodes(mSelectionBeforeBox);
        mSelectionBox->setGeometry(QRect(mSelectionStart, QSize()));
        mSelectionBox->show();
        notifySelection();
    }
    event->accept();
}

void RenderGraphCanvas::mouseMoveEvent(QMouseEvent* event)
{
    if (mIsPanning == true)
    {
        const QPoint delta = event->position().toPoint() - mPanPosition;
        mPanPosition = event->position().toPoint();
        mLinkPointer = mPanPosition;
        panBy(delta);
        event->accept();
        return;
    }
    if (mReroutesOrNull->UpdateGesture(mapToScene(event->position().toPoint())) == true)
    {
        event->accept();
        return;
    }
    if (mCommentsOrNull->UpdateGesture(mapToScene(event->position().toPoint())) == true)
    {
        event->accept();
        return;
    }
    if (mIsBoxSelecting == true)
    {
        const QRect rectangle = QRect(mSelectionStart, event->position().toPoint()).normalized();
        mSelectionBox->setGeometry(rectangle);
        const QRectF sceneRectangle = mapToScene(rectangle).boundingRect();
        QStringList selected = mSelectionBeforeBox;
        for (const NodeView* view : std::as_const(mNodes))
        {
            if (view->IsMovable == true && view->Frame->isVisible() == true &&
                sceneRectangle.intersects(view->Frame->sceneBoundingRect()) == true &&
                selected.contains(view->Id) == false)
            {
                selected.append(view->Id);
            }
        }
        SelectNodes(selected);
        event->accept();
        return;
    }
    const QPointF position = mapToScene(event->position().toPoint());
    if (mLinkPreviewOrNull != nullptr)
    {
        if (viewport()->rect().contains(event->position().toPoint()) == false)
        {
            hideLinkFeedback();
            event->accept();
            return;
        }
        previewLinkAt(event->position().toPoint());
        event->accept();
        return;
    }
    if (mIsDragging == true)
    {
        UpdateDrag(position - mPressPosition);
        event->accept();
        return;
    }
    bool isOutput = false;
    const QString port = portAt(position, isOutput);
    const QString hoveredNode = nodeAt(position);
    if (port != mHoveredPort || isOutput != mIsHoveredOutput || hoveredNode != mHoveredNode)
    {
        mHoveredPort = port;
        mIsHoveredOutput = isOutput;
        mHoveredNode = hoveredNode;
        updateConnectionHighlight();
    }
    bool isResourceOutput = isOutput;
    QString resourceEndpoint = port;
    if (resourceEndpoint.isEmpty() == true && nodeAt(position).isEmpty() == true)
    {
        QString destination;
        resourceEndpoint = edgeAt(position, destination);
        isResourceOutput = true;
    }
    if (resourceEndpoint.isEmpty() == false)
    {
        Q_EMIT ResourceHovered(resourceEndpoint, isResourceOutput);
    }
    QGraphicsView::mouseMoveEvent(event);
}

void RenderGraphCanvas::mouseReleaseEvent(QMouseEvent* event)
{
    if (mIsPanning == true && (event->button() == Qt::MiddleButton || event->button() == Qt::LeftButton))
    {
        mIsPanning = false;
        setCursor(mIsSpacePressed == true ? Qt::OpenHandCursor : Qt::ArrowCursor);
        event->accept();
        return;
    }
    if (event->button() == Qt::LeftButton && mReroutesOrNull->EndGesture() == true)
    {
        event->accept();
        return;
    }
    if (event->button() == Qt::LeftButton && mCommentsOrNull->EndGesture() == true)
    {
        event->accept();
        return;
    }
    if (mIsBoxSelecting == true && event->button() == Qt::LeftButton)
    {
        mouseMoveEvent(event);
        mIsBoxSelecting = false;
        mSelectionBox->hide();
        notifySelection();
        event->accept();
        return;
    }
    if (mLinkPreviewOrNull != nullptr)
    {
        const QString from = mLinkFrom;
        cancelLink();
        const QPoint point = event->position().toPoint();
        if (viewport()->rect().contains(point) == false)
        {
            event->accept();
            return;
        }
        const QPointF position = mapToScene(point);
        bool isOutput = false;
        const QString to = portAt(position, isOutput);
        const bool isClick =
            (point - mapFromScene(mPressPosition)).manhattanLength() < QApplication::startDragDistance();
        if (isClick == true)
        {
            // A plain click on an output offers nodes that accept it, placed a column gap to the right.
            Q_EMIT ConnectQuickAddRequested(from, GetPortPosition(from, true) + QPointF(QUICK_ADD_PORT_GAP, 0));
        }
        else if (to.isEmpty() == false && isOutput == true)
        {
            Q_EMIT LinkRejected(QStringLiteral("Links end at an input; this is an output."));
        }
        else if (to.isEmpty() == false)
        {
            static_cast<void>(RequestLink(from, to, true));
        }
        else if (const QString body = nodeAt(position); body.isEmpty() == false)
        {
            // Released on a card away from its ports: a free input that accepts the wire, else a new one. The
            // wire's own card is not a target, as while dragging.
            if (body != GetEndpointNode(from))
            {
                static_cast<void>(RequestBodyLink(from, body));
            }
        }
        else if (itemAt(point) == nullptr)
        {
            // Released on empty canvas: offer nodes that accept the wire, with their input at the drop point.
            Q_EMIT ConnectQuickAddRequested(from, position);
        }
        event->accept();
        return;
    }
    if (mIsDragging == true)
    {
        EndDrag();
        event->accept();
        return;
    }
    QGraphicsView::mouseReleaseEvent(event);
}

void RenderGraphCanvas::mouseDoubleClickEvent(QMouseEvent* event)
{
    if (event->button() != Qt::LeftButton)
    {
        QGraphicsView::mouseDoubleClickEvent(event);
        return;
    }
    const QString node = nodeAt(mapToScene(event->position().toPoint()));
    if (node.isEmpty() == false && ActivateNode(node) == true)
    {
        event->accept();
        return;
    }
    const QPointF position = mapToScene(event->position().toPoint());
    bool isOutput = false;
    if (node.isEmpty() == true && portAt(position, isOutput).isEmpty() == true)
    {
        if (mReroutesOrNull->HasPointAt(position) == true)
        {
            event->accept();
            return;
        }
        QString to;
        const QString from = edgeAt(position, to);
        if (from.isEmpty() == false)
        {
            mReroutesOrNull->AddPoint(from, to, findRerouteSegment(from, to, position), position);
            event->accept();
            return;
        }
    }
    if (node.isEmpty() == true && mCommentsOrNull->ActivateAt(mapToScene(event->position().toPoint())) == true)
    {
        event->accept();
        return;
    }
    // Empty canvas: no node, port, wire or interface box under the pointer.
    if (node.isEmpty() == true && itemAt(event->position().toPoint()) == nullptr)
    {
        Q_EMIT QuickAddRequested(mapToScene(event->position().toPoint()));
        event->accept();
        return;
    }
    QGraphicsView::mouseDoubleClickEvent(event);
}

void RenderGraphCanvas::keyPressEvent(QKeyEvent* event)
{
    if (event->key() == Qt::Key_Space)
    {
        mIsSpacePressed = true;
        setCursor(Qt::OpenHandCursor);
        event->accept();
        return;
    }
    if (event->key() == Qt::Key_A && event->modifiers() == Qt::ShiftModifier)
    {
        const QPoint pointer = viewport()->mapFromGlobal(QCursor::pos());
        Q_EMIT QuickAddRequested(
            mapToScene(viewport()->rect().contains(pointer) == true ? pointer : viewport()->rect().center()));
        event->accept();
        return;
    }
    if (event->matches(QKeySequence::Copy) == true || event->matches(QKeySequence::Paste) == true)
    {
        if (event->matches(QKeySequence::Copy) == true)
        {
            Q_EMIT CopyRequested();
        }
        else
        {
            Q_EMIT PasteRequested();
        }
        event->accept();
        return;
    }
    if (event->matches(QKeySequence::SelectAll) == true)
    {
        SelectAllNodes();
        event->accept();
        return;
    }
    if (event->key() == Qt::Key_Escape)
    {
        if (mReroutesOrNull->CancelGesture() == true || mReroutesOrNull->ClearSelection() == true)
        {
            event->accept();
            return;
        }
        if (mCommentsOrNull->CancelGesture() == true)
        {
            event->accept();
            return;
        }
        if (mNavigation->GetTraceDirection() != RenderGraphTraceDirection::None && mLinkPreviewOrNull == nullptr &&
            mIsDragging == false && mIsBoxSelecting == false && mIsPanning == false)
        {
            mNavigation->SetTraceDirection(RenderGraphTraceDirection::None);
            event->accept();
            return;
        }
        cancelLink();
        mIsBoxSelecting = false;
        mSelectionBox->hide();
        UpdateDrag({});
        mIsDragging = false;
        mDragNodes.clear();
        mDragOrigins.clear();
        mScene->clearSelection();
        for (EdgeView* edge : std::as_const(mEdges))
        {
            edge->Path->setData(0, false);
            if (edge->IsEditable == true)
            {
                edge->Path->setPen(QPen(GetEdgeColour(), RESTING_EDGE_WIDTH));
            }
        }
        updateSelection();
        notifySelection();
        event->accept();
        return;
    }
    if ((event->key() == Qt::Key_Return || event->key() == Qt::Key_Enter) && event->modifiers() == Qt::NoModifier &&
        GetSelectedNodes().size() == 1)
    {
        // Return activates the selected node as a double-click does: node Details or Subgraph entry.
        static_cast<void>(ActivateNode(GetSelectedNodes().constFirst()));
        event->accept();
        return;
    }
    if (event->key() != Qt::Key_Delete && event->key() != Qt::Key_Backspace)
    {
        QGraphicsView::keyPressEvent(event);
        return;
    }
    if (mReroutesOrNull->DeleteSelectedPoint() == true)
    {
        event->accept();
        return;
    }
    for (const EdgeView* edge : std::as_const(mEdges))
    {
        if (edge->IsEditable == true && edge->Path->data(0).toBool() == true)
        {
            Q_EMIT DisconnectRequested(edge->From, edge->To);
            event->accept();
            return;
        }
    }
    const QStringList selected = GetSelectedNodes();
    if (selected.size() == 1)
    {
        Q_EMIT RemoveRequested(selected.first());
    }
    else if (selected.isEmpty() == false)
    {
        Q_EMIT RemoveNodesRequested(selected);
    }
    event->accept();
}

void RenderGraphCanvas::keyReleaseEvent(QKeyEvent* event)
{
    if (event->key() == Qt::Key_Space && event->isAutoRepeat() == false)
    {
        mIsSpacePressed = false;
        if (mIsPanning == false)
        {
            unsetCursor();
        }
        event->accept();
        return;
    }
    QGraphicsView::keyReleaseEvent(event);
}

void RenderGraphCanvas::focusOutEvent(QFocusEvent* event)
{
    static_cast<void>(mReroutesOrNull->CancelGesture());
    static_cast<void>(mCommentsOrNull->CancelGesture());
    mIsSpacePressed = false;
    mIsPanning = false;
    mIsBoxSelecting = false;
    mSelectionBox->hide();
    unsetCursor();
    QGraphicsView::focusOutEvent(event);
}

void RenderGraphCanvas::wheelEvent(QWheelEvent* event)
{
    // A touchpad has no middle button, so its two-finger scroll pans like middle-drag.
    // Scroll phases identify macOS/Wayland scroll surfaces; a plain mouse wheel has none.
    // Ctrl (Command on macOS) zooms from any device, which is also how Windows precision
    // touchpads commonly deliver pinch.
    const QPointingDevice* deviceOrNull = event->pointingDevice();
    const bool isScrollSurface =
        event->phase() != Qt::NoScrollPhase ||
        (deviceOrNull != nullptr && deviceOrNull->type() == QInputDevice::DeviceType::TouchPad);
    if (isScrollSurface == true && event->modifiers().testFlag(Qt::ControlModifier) == false)
    {
        const QPoint delta =
            event->pixelDelta().isNull() == false
                ? event->pixelDelta()
                : (QPointF(event->angleDelta()) * (PAN_PIXELS_PER_WHEEL_NOTCH / WHEEL_NOTCH)).toPoint();
        panBy(delta);
        event->accept();
        return;
    }
    const float64 steps = event->pixelDelta().isNull() == false ? event->pixelDelta().y() / SCROLL_PIXELS_PER_ZOOM_STEP
                                                                : event->angleDelta().y() / WHEEL_NOTCH;
    zoomAt(math::Pow(ZOOM_STEP, steps), event->position());
    event->accept();
}

bool RenderGraphCanvas::viewportEvent(QEvent* event)
{
    if (event->type() == QEvent::Leave)
    {
        hideLinkFeedback();
        mHoveredPort.clear();
        mHoveredNode.clear();
        updateConnectionHighlight();
    }
    if (event->type() == QEvent::NativeGesture)
    {
        QNativeGestureEvent* gesture = static_cast<QNativeGestureEvent*>(event);
        if (gesture->gestureType() == Qt::ZoomNativeGesture)
        {
            // Thanks to Qt Group, QNativeGestureEvent, "Detailed Description" and
            // constructor: macOS/Wayland pinch values are incremental magnification,
            // applied as 1 + value. Two-finger scrolling remains a separate wheel event.
            // https://doc.qt.io/qt-6/qnativegestureevent.html
            zoomAt(1 + gesture->value(), gesture->position());
            event->accept();
            return true;
        }
        if (gesture->gestureType() == Qt::SmartZoomNativeGesture)
        {
            // macOS two-finger double-tap: recover from a lost view by framing the graph.
            FitGraph();
            event->accept();
            return true;
        }
        if (gesture->gestureType() == Qt::BeginNativeGesture || gesture->gestureType() == Qt::EndNativeGesture)
        {
            event->accept();
            return true;
        }
    }
    const bool isHandled = QGraphicsView::viewportEvent(event);
    if (event->type() == QEvent::Resize)
    {
        // Scroll bars appearing or disappearing resize the viewport without resizing the canvas.
        placeMinimap();
    }
    return isHandled;
}

void RenderGraphCanvas::panBy(QPoint delta)
{
    // Content follows the pointer or fingers: a positive delta reveals the left/top.
    horizontalScrollBar()->setValue(horizontalScrollBar()->value() - delta.x());
    verticalScrollBar()->setValue(verticalScrollBar()->value() - delta.y());
}

void RenderGraphCanvas::zoomAt(float64 factor, QPointF position)
{
    if (math::IsFinite(factor) == false || factor <= 0 || factor == 1)
    {
        return;
    }
    const float64 current = transform().m11();
    if (math::IsFinite(current) == false || current <= 0)
    {
        return;
    }
    const float64 scaled = current * factor;
    const float64 target = math::IsFinite(scaled) == true ? math::Clamp(scaled, MINIMUM_VIEW_SCALE, MAXIMUM_VIEW_SCALE)
                                                          : MAXIMUM_VIEW_SCALE;
    const QPointF before = viewportTransform().inverted().map(position);
    scale(target / current, target / current);
    const QPointF after = viewportTransform().inverted().map(position);
    const QPointF offset = after - before;
    translate(offset.x(), offset.y());
    updateSemanticZoom();
}
} // namespace ludus::editor
