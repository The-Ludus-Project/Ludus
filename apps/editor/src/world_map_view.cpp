// World Map widget (WB01). See docs/development/editor-workspace.md#plan-a-world-on-the-map and
// docs/architecture/world-building.md#map-and-landforms.

#include "internal/world_map_view.h"

#include "design_tokens.h"
#include "internal/editor_icons.h"
#include "internal/theme_colour.h"
#include "internal/theme_fonts.h"

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/math/scalar.hpp>

#include <QAction>
#include <QContextMenuEvent>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPolygonF>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>
#include <QWheelEvent>

#if !defined(Q_OS_WASM)
#    include <QPromise>
#    include <QtConcurrent/QtConcurrentRun>
#endif

namespace ludus::editor
{
using namespace foundation;

namespace
{
/// Fraction of the widget kept as a margin around framed content.
constexpr float64 FRAME_MARGIN_FRACTION = 0.1;
/// Zoom factor per wheel notch and per +/- key.
constexpr float64 ZOOM_STEP = 1.25;
/// Angle delta of one wheel notch, in eighths of a degree (Qt's unit).
constexpr float64 WHEEL_NOTCH_DELTA = 120;
/// Fraction of the widget an arrow key pans.
constexpr float64 KEY_PAN_FRACTION = 0.125;
/// Extent framed around a lone point or an empty World, in metres.
constexpr float64 DEFAULT_FRAME_METRES = 100;
/// Longest scale bar and target grid spacing, in pixels.
constexpr float64 SCALE_BAR_MAXIMUM_PIXELS = 120;
constexpr float64 GRID_TARGET_PIXELS = 80;
/// Grid lines drawn at most along each axis; finer grids are skipped rather than drawn as noise.
constexpr int32 MAX_GRID_LINES = 400;
/// Radius of a point feature's marker, in pixels.
constexpr float64 MARKER_RADIUS_PIXELS = 5;
/// Zoom at or below which every feature is labelled; coarser zooms label only the selection.
constexpr float64 LABEL_ALL_METRES_PER_PIXEL = 2;
/// Opacity of hidden entities and footprint fills, from 0 to 255.
constexpr int32 HIDDEN_ALPHA = 110;
constexpr int32 FOOTPRINT_FILL_ALPHA = 40;
constexpr int32 AREA_FILL_ALPHA = 24;
constexpr int32 PANEL_ALPHA = 210;
/// Size of the legend's swatches and the compass, in pixels.
constexpr int32 SWATCH_PIXELS = 10;
constexpr int32 RAMP_WIDTH_PIXELS = 96;
constexpr float64 COMPASS_LENGTH_PIXELS = 22;
/// Smallest map side, in pixels: room for the compass, scale bar and legend.
constexpr int32 MINIMUM_SIDE_PIXELS = 160;
/// Player arrowhead, relative to the marker radius: the tip ahead of its centre and the notch behind it. The notch
/// marks the back; a plain triangle this small is nearly equilateral and could point along any of its corners.
constexpr float64 PLAYER_TIP_SCALE = 1.6;
constexpr float64 PLAYER_NOTCH_SCALE = 0.35;
/// Half side of an object's square, reach of the diamond and half width of the terrain cross's arms, relative to the
/// marker radius, so the markers look about equally large.
constexpr float64 SQUARE_SCALE = 0.85;
constexpr float64 DIAMOND_SCALE = 1.25;
constexpr float64 CROSS_ARM_SCALE = 0.35;
/// Marker radius in the legend, in pixels.
constexpr float64 LEGEND_MARKER_RADIUS_PIXELS = 4;
/// Up on the map: the way the legend's player marker points.
constexpr QPointF NORTH_PLAN(0, -1);
/// Legend width beyond the height ramp, for the minimum and maximum labels.
constexpr int32 LEGEND_LABEL_WIDTH_PIXELS = 72;
/// Ground colours from the lowest to the highest covered sample.
constexpr QRgb GROUND_LOW = 0xFF2F5A3C;
constexpr QRgb GROUND_MIDDLE = 0xFF9C9468;
constexpr QRgb GROUND_HIGH = 0xFFEAEAE4;
/// Pen widths in pixels.
constexpr float64 SELECTED_PEN_PIXELS = 2.5;
constexpr float64 THIN_PEN_PIXELS = 1;

[[nodiscard]] QColor GetLayerColour(WorldMapLayer layer)
{
    switch (layer)
    {
        case WorldMapLayer::Terrain:
            return GetCanvasColour(design::ThemeColour::StatusSuccess);
        case WorldMapLayer::Objects:
            return GetCanvasColour(design::ThemeColour::AxisZ);
        case WorldMapLayer::Lights:
            return GetCanvasColour(design::ThemeColour::SyntaxFunction);
        case WorldMapLayer::Players:
            return GetCanvasColour(design::ThemeColour::AccentPrimary);
        case WorldMapLayer::Areas:
            return GetCanvasColour(design::ThemeColour::SyntaxKeyword);
        case WorldMapLayer::Ground:
        case WorldMapLayer::Other:
            break;
    }
    return GetCanvasColour(design::ThemeColour::TextHudQuiet);
}

/// Outline of a feature's marker. Each layer has its own shape, so the layers differ without colour, and only a
/// player's marker has a direction: the one Play starts looking in.
// Thanks to Rune Madsen, "Basic shapes", Programming Design Systems, sections Rectangle, Ellipse and Triangle: a
// rectangle and an ellipse have no direction and a triangle has one.
// https://programmingdesignsystems.com/shape/basic-shapes/ Ludus notches the triangle so its back is unmistakable.
[[nodiscard]] QPainterPath
MakeMarkerPath(WorldMapLayer layer, QPointF centrePixel, float64 radiusPixels, QPointF facingPlan)
{
    QPainterPath path;
    switch (layer)
    {
        case WorldMapLayer::Players: {
            if (facingPlan.isNull() == true)
            {
                break;
            }
            const QPointF ahead = facingPlan * radiusPixels;
            const QPointF side(-ahead.y(), ahead.x());
            path.addPolygon(QPolygonF({centrePixel + ahead * PLAYER_TIP_SCALE,
                                       centrePixel - ahead + side,
                                       centrePixel - ahead * PLAYER_NOTCH_SCALE,
                                       centrePixel - ahead - side}));
            path.closeSubpath();
            return path;
        }
        case WorldMapLayer::Objects: {
            const float64 half = radiusPixels * SQUARE_SCALE;
            path.addRect(QRectF(centrePixel.x() - half, centrePixel.y() - half, 2 * half, 2 * half));
            return path;
        }
        case WorldMapLayer::Terrain: {
            const float64 arm = radiusPixels * CROSS_ARM_SCALE;
            path.addRect(QRectF(centrePixel.x() - radiusPixels, centrePixel.y() - arm, 2 * radiusPixels, 2 * arm));
            QPainterPath upright;
            upright.addRect(QRectF(centrePixel.x() - arm, centrePixel.y() - radiusPixels, 2 * arm, 2 * radiusPixels));
            return path.united(upright);
        }
        case WorldMapLayer::Other: {
            const float64 reach = radiusPixels * DIAMOND_SCALE;
            path.addPolygon(QPolygonF({centrePixel + QPointF(0, -reach),
                                       centrePixel + QPointF(reach, 0),
                                       centrePixel + QPointF(0, reach),
                                       centrePixel + QPointF(-reach, 0)}));
            path.closeSubpath();
            return path;
        }
        case WorldMapLayer::Lights:
        case WorldMapLayer::Ground:
        case WorldMapLayer::Areas:
            break;
    }
    path.addEllipse(centrePixel, radiusPixels, radiusPixels);
    return path;
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the colours at t = 0 and t = 1.
[[nodiscard]] QRgb MixColour(QRgb first, QRgb second, float64 t) noexcept
{
    const auto mix = [t](int32 a, int32 b) { return static_cast<int32>(math::Floor(a + (b - a) * t + 0.5)); };
    return qRgb(mix(qRed(first), qRed(second)), mix(qGreen(first), qGreen(second)), mix(qBlue(first), qBlue(second)));
}

[[nodiscard]] QRgb GetGroundColour(float64 t) noexcept
{
    const float64 clamped = math::Clamp(t, 0.0, 1.0);
    return clamped < 0.5 ? MixColour(GROUND_LOW, GROUND_MIDDLE, clamped * 2)
                         : MixColour(GROUND_MIDDLE, GROUND_HIGH, (clamped - 0.5) * 2);
}

[[nodiscard]] QBrush MakeMissingBrush()
{
    return QBrush(GetCanvasColour(design::ThemeColour::TextDisabled), Qt::BDiagPattern);
}
} // namespace

WorldMapView::WorldMapView(QWidget* parentOrNull) : QWidget(parentOrNull), mLayers(MakeAllWorldMapLayersVisible())
{
    setObjectName(QStringLiteral("worldMap"));
    setAccessibleName(QStringLiteral("World Map"));
    setAccessibleDescription(QStringLiteral("Plan view of the World, north up. Click to select, drag the selected "
                                            "object to move it, drag elsewhere to pan and scroll to zoom."));
    setFocusPolicy(Qt::StrongFocus);
    setMouseTracking(false);
    setMinimumSize(MINIMUM_SIDE_PIXELS, MINIMUM_SIDE_PIXELS);
    mSummaryTimer = new QTimer(this);
    mSummaryTimer->setSingleShot(true);
    mSummaryTimer->setInterval(SUMMARY_DELAY_MILLISECONDS);
    connect(mSummaryTimer, &QTimer::timeout, this, &WorldMapView::startSummary);
}

WorldMapView::~WorldMapView()
{
    // The worker owns copies of its inputs; raising the flag only lets it finish early.
    CancelSummary();
}

void WorldMapView::SetContent(const QList<WorldMapFeature>& features,
                              const QList<WorldMapArea>& areas,
                              const QList<WorldMapGroundSource>& groundSources,
                              uint64 revision,
                              uint64 documentGeneration,
                              bool canEdit)
{
    const bool hasGroundChanged = revision != mRevision || documentGeneration != mDocumentGeneration ||
                                  groundSources.size() != mGroundSources.size();
    mFeatures = features;
    mAreas = areas;
    mGroundSources = groundSources;
    mRevision = revision;
    mDocumentGeneration = documentGeneration;
    mCanEdit = canEdit;
    bool hasGestureTarget = mGestureKey.isEmpty() == true;
    for (const WorldMapFeature& feature : mFeatures)
    {
        hasGestureTarget = hasGestureTarget == true || feature.Key == mGestureKey;
    }
    if ((mGesture == Gesture::Move && (hasGestureTarget == false || mCanEdit == false)) ||
        (mGesture == Gesture::Outline && mCanEdit == false))
    {
        cancelGesture();
    }
    if (mGroundSources.isEmpty() == true)
    {
        CancelSummary();
        mSummary = {};
        mSummaryImage = {};
        Q_EMIT SummaryChanged();
    }
    else if (hasGroundChanged == true || mSummary.IsEmpty() == true)
    {
        scheduleSummary();
    }
    update();
}

void WorldMapView::SetSelection(const QString& entityKey, const QString& areaId)
{
    if (entityKey == mSelectedEntity && areaId == mSelectedArea)
    {
        return;
    }
    if (mGesture == Gesture::Move && entityKey != mGestureKey)
    {
        cancelGesture();
    }
    mSelectedEntity = entityKey;
    mSelectedArea = areaId;
    update();
}

void WorldMapView::SetViewState(const ViewState& state)
{
    ViewState clamped = state;
    clamped.MetresPerPixel = math::Clamp(state.MetresPerPixel, MINIMUM_METRES_PER_PIXEL, MAXIMUM_METRES_PER_PIXEL);
    if (math::IsFinite(clamped.CenterPlan.x()) == false || math::IsFinite(clamped.CenterPlan.y()) == false ||
        math::IsFinite(clamped.MetresPerPixel) == false)
    {
        return;
    }
    clamped.CenterPlan.setX(
        math::Clamp(clamped.CenterPlan.x(), -MAX_WORLD_MAP_COORDINATE_METRES, MAX_WORLD_MAP_COORDINATE_METRES));
    clamped.CenterPlan.setY(
        math::Clamp(clamped.CenterPlan.y(), -MAX_WORLD_MAP_COORDINATE_METRES, MAX_WORLD_MAP_COORDINATE_METRES));
    if (clamped == mView)
    {
        return;
    }
    mView = clamped;
    scheduleSummary();
    update();
    Q_EMIT ViewChanged();
}

void WorldMapView::FramePlan(const QRectF& boundsPlan)
{
    const QRectF bounds = boundsPlan.normalized();
    ViewState state = mView;
    state.CenterPlan = bounds.center();
    if (bounds.width() > 0 || bounds.height() > 0)
    {
        const float64 usableWidth = math::Max(1.0, width() * (1 - 2 * FRAME_MARGIN_FRACTION));
        const float64 usableHeight = math::Max(1.0, height() * (1 - 2 * FRAME_MARGIN_FRACTION));
        state.MetresPerPixel = math::Max(bounds.width() / usableWidth, bounds.height() / usableHeight);
    }
    SetViewState(state);
}

void WorldMapView::FrameAll()
{
    QRectF content = getAllContentPlan();
    if (content.isNull() == true && content.topLeft().isNull() == true && mFeatures.isEmpty() == true &&
        mAreas.isEmpty() == true)
    {
        content = QRectF(QPointF(-DEFAULT_FRAME_METRES * 0.5, -DEFAULT_FRAME_METRES * 0.5),
                         QSizeF(DEFAULT_FRAME_METRES, DEFAULT_FRAME_METRES));
    }
    else if (content.width() < DEFAULT_FRAME_METRES && content.height() < DEFAULT_FRAME_METRES)
    {
        const QPointF center = content.center();
        content = QRectF(center - QPointF(DEFAULT_FRAME_METRES * 0.5, DEFAULT_FRAME_METRES * 0.5),
                         QSizeF(DEFAULT_FRAME_METRES, DEFAULT_FRAME_METRES));
    }
    FramePlan(content);
}

bool WorldMapView::FrameSelection()
{
    for (const WorldMapArea& area : mAreas)
    {
        if (area.Id == mSelectedArea)
        {
            FramePlan(area.BoundsPlan);
            return true;
        }
    }
    for (const WorldMapFeature& feature : mFeatures)
    {
        if (feature.Key != mSelectedEntity)
        {
            continue;
        }
        if (feature.FootprintPlan.isNull() == false)
        {
            FramePlan(feature.FootprintPlan);
        }
        else
        {
            ViewState state = mView;
            state.CenterPlan = feature.PositionPlan;
            SetViewState(state);
        }
        return true;
    }
    return false;
}

void WorldMapView::SetLayerVisible(WorldMapLayer layer, bool isVisible)
{
    bool& isShown = mLayers[static_cast<usize>(layer)];
    if (isShown == isVisible)
    {
        return;
    }
    isShown = isVisible;
    if (layer == WorldMapLayer::Ground)
    {
        if (isVisible == true)
        {
            scheduleSummary();
        }
        else
        {
            CancelSummary();
        }
    }
    update();
    Q_EMIT LayersChanged();
}

void WorldMapView::SetTool(Tool tool)
{
    if (tool == mTool)
    {
        return;
    }
    cancelGesture();
    mTool = tool;
    setCursor(tool == Tool::OutlineArea ? Qt::CrossCursor : Qt::ArrowCursor);
}

QPointF WorldMapView::MapToPlan(QPointF positionPixel) const noexcept
{
    const QPointF halfSize(width() * 0.5, height() * 0.5);
    return (positionPixel - halfSize) * mView.MetresPerPixel + mView.CenterPlan;
}

QPointF WorldMapView::MapFromPlan(QPointF positionPlan) const noexcept
{
    const QPointF halfSize(width() * 0.5, height() * 0.5);
    return (positionPlan - mView.CenterPlan) / mView.MetresPerPixel + halfSize;
}

QRectF WorldMapView::mapRectFromPlan(const QRectF& boundsPlan) const noexcept
{
    return QRectF(MapFromPlan(boundsPlan.topLeft()), MapFromPlan(boundsPlan.bottomRight())).normalized();
}

QRectF WorldMapView::GetVisiblePlan() const noexcept
{
    return QRectF(MapToPlan(QPointF(0, 0)), MapToPlan(QPointF(width(), height()))).normalized();
}

QList<WorldMapHit> WorldMapView::PickAt(QPointF positionPixel) const
{
    return PickWorldMap(mFeatures,
                        mAreas,
                        mLayers,
                        MapToPlan(positionPixel),
                        PICK_RADIUS_PIXELS * mView.MetresPerPixel);
}

QRectF WorldMapView::getAllContentPlan() const
{
    WorldMapBounds content;
    for (const WorldMapFeature& feature : mFeatures)
    {
        if (mLayers[static_cast<usize>(feature.Layer)] == false)
        {
            continue;
        }
        content.Include(feature.PositionPlan);
        if (feature.FootprintPlan.isNull() == false)
        {
            content.Include(feature.FootprintPlan);
        }
    }
    if (mLayers[static_cast<usize>(WorldMapLayer::Areas)] == true)
    {
        for (const WorldMapArea& area : mAreas)
        {
            content.Include(area.BoundsPlan);
        }
    }
    return content.HasContent == true ? content.BoundsPlan : QRectF();
}

bool WorldMapView::IsSummaryPending() const noexcept
{
    return mSummaryWatcherOrNull != nullptr || mSummaryTimer->isActive() == true;
}

bool WorldMapView::IsSummaryStale() const noexcept
{
    return mSummary.IsEmpty() == false &&
           (mSummary.Revision != mRevision || mSummary.DocumentGeneration != mDocumentGeneration);
}

void WorldMapView::RequestSummaryNow()
{
    mSummaryTimer->stop();
    startSummary();
}

void WorldMapView::CancelSummary()
{
    mSummaryTimer->stop();
    if (mSummaryWatcherOrNull == nullptr)
    {
        return;
    }
    if (mSummaryCancel.isNull() == false)
    {
        mSummaryCancel->storeRelaxed(1);
    }
    mSummaryWatcherOrNull->cancel();
    // The watcher stays alive until its job finishes; summaryFinished then drops whatever it returns.
    mSummaryWatcherOrNull = nullptr;
    mSummaryCancel.clear();
    ++mSummaryCancellations;
    Q_EMIT SummaryChanged();
}

void WorldMapView::scheduleSummary()
{
    if (mGroundSources.isEmpty() == true || mLayers[static_cast<usize>(WorldMapLayer::Ground)] == false)
    {
        return;
    }
    mSummaryTimer->start();
    Q_EMIT SummaryChanged();
}

void WorldMapView::startSummary()
{
    if (mGroundSources.isEmpty() == true || mLayers[static_cast<usize>(WorldMapLayer::Ground)] == false ||
        width() <= 0 || height() <= 0)
    {
        return;
    }
    // A newer view or revision supersedes the running job; its last published summary stays drawn.
    CancelSummary();
    WorldMapSummaryRequest request;
    request.Sequence = ++mSummarySequence;
    request.Revision = mRevision;
    request.DocumentGeneration = mDocumentGeneration;
    request.BoundsPlan = GetVisiblePlan();
    request.Columns = math::Clamp(width() / WORLD_MAP_SUMMARY_PIXELS_PER_SAMPLE, 1, MAX_WORLD_MAP_SUMMARY_SAMPLES);
    request.Rows = math::Clamp(height() / WORLD_MAP_SUMMARY_PIXELS_PER_SAMPLE, 1, MAX_WORLD_MAP_SUMMARY_SAMPLES);
    request.Sources = mGroundSources;
    mRequestedSequence = request.Sequence;
#if !defined(Q_OS_WASM)
    const QSharedPointer<QAtomicInt> cancel = QSharedPointer<QAtomicInt>::create(0);
    mSummaryCancel = cancel;
    QFutureWatcher<WorldMapSummary>* watcher = new QFutureWatcher<WorldMapSummary>(this);
    mSummaryWatcherOrNull = watcher;
    connect(watcher, &QFutureWatcher<WorldMapSummary>::finished, this, [this, watcher]() {
        summaryFinished(*watcher);
    });
    Q_EMIT SummaryChanged();
    watcher->setFuture(QtConcurrent::run([request, cancel](QPromise<WorldMapSummary>& inoutPromise) {
        WorldMapSummary summary;
        if (ComputeWorldMapSummary(request, cancel.data(), summary) == WorldMapSummaryStatus::Ready &&
            inoutPromise.isCanceled() == false)
        {
            inoutPromise.addResult(foundation::Move(summary));
        }
    }));
#else
    // The browser editor has no worker threads; the request is already bounded by the visible samples.
    WorldMapSummary summary;
    if (ComputeWorldMapSummary(request, nullptr, summary) == WorldMapSummaryStatus::Ready)
    {
        mSummary = foundation::Move(summary);
        rebuildSummaryImage();
        update();
    }
    Q_EMIT SummaryChanged();
#endif
}

#if !defined(Q_OS_WASM)
void WorldMapView::summaryFinished(QFutureWatcher<WorldMapSummary>& inoutWatcher)
{
    inoutWatcher.deleteLater();
    const bool isCurrent = &inoutWatcher == mSummaryWatcherOrNull;
    if (isCurrent == true)
    {
        mSummaryWatcherOrNull = nullptr;
        mSummaryCancel.clear();
        Q_EMIT SummaryChanged();
    }
    if (inoutWatcher.isCanceled() == true || inoutWatcher.future().resultCount() == 0)
    {
        return;
    }
    WorldMapSummary summary = inoutWatcher.result();
    if (isCurrent == false || summary.Sequence != mRequestedSequence)
    {
        // Started before the latest resize, pan or edit: keep the published summary and wait for the newer one.
        ++mRejectedSummaries;
        return;
    }
    mSummary = foundation::Move(summary);
    rebuildSummaryImage();
    update();
    Q_EMIT SummaryChanged();
}
#endif

void WorldMapView::rebuildSummaryImage()
{
    if (mSummary.IsEmpty() == true)
    {
        mSummaryImage = {};
        return;
    }
    QImage image(mSummary.Columns, mSummary.Rows, QImage::Format_ARGB32);
    const float64 range = static_cast<float64>(mSummary.MaximumMetres) - static_cast<float64>(mSummary.MinimumMetres);
    for (int32 row = 0; row < mSummary.Rows; ++row)
    {
        QRgb* line = reinterpret_cast<QRgb*>(image.scanLine(row));
        for (int32 column = 0; column < mSummary.Columns; ++column)
        {
            const float32 height = mSummary.HeightsMetres[static_cast<qsizetype>(row) * mSummary.Columns + column];
            // Missing samples stay transparent, so the hatching beneath shows; a zero height gets a ramp colour.
            line[column] =
                math::IsNaN(height) == true
                    ? qRgba(0, 0, 0, 0)
                    : GetGroundColour(
                          range > 0
                              ? (static_cast<float64>(height) - static_cast<float64>(mSummary.MinimumMetres)) / range
                              : 0.5);
        }
    }
    mSummaryImage = foundation::Move(image);
}

QString WorldMapView::DescribeSummary() const
{
    if (mGroundSources.isEmpty() == true)
    {
        return QStringLiteral("No terrain: the map shows no ground heights.");
    }
    if (mLayers[static_cast<usize>(WorldMapLayer::Ground)] == false)
    {
        return QStringLiteral("Ground heights hidden.");
    }
    if (mSummary.IsEmpty() == true)
    {
        return QStringLiteral("Sampling ground heights…");
    }
    const float64 spacing = mSummary.BoundsPlan.width() / mSummary.Columns;
    QString text = mSummary.CoveredSamples == 0
                       ? QStringLiteral("No terrain in this extent (hatched).")
                       : QStringLiteral("Ground %1 to %2 at %3 per sample")
                             .arg(FormatWorldMapLength(static_cast<float64>(mSummary.MinimumMetres)),
                                  FormatWorldMapLength(static_cast<float64>(mSummary.MaximumMetres)),
                                  FormatWorldMapLength(spacing));
    text += QStringLiteral(", World revision %1.").arg(mSummary.Revision);
    if (IsSummaryStale() == true)
    {
        text += QStringLiteral(" Stale: the World is at revision %1; updating.").arg(mRevision);
    }
    else if (IsSummaryPending() == true)
    {
        text += QStringLiteral(" Updating for this view.");
    }
    if (mSummary.Failures.isEmpty() == false)
    {
        text += QStringLiteral(" Not sampled: ") + mSummary.Failures.join(QLatin1Char(' '));
    }
    return text;
}

void WorldMapView::cancelGesture()
{
    if (mGesture == Gesture::None)
    {
        return;
    }
    mGesture = Gesture::None;
    mGestureKey.clear();
    mGestureDeltaPlan = {};
    update();
}

void WorldMapView::chooseHit(const WorldMapHit& hit)
{
    if (hit.HitKind == WorldMapHit::Kind::Area)
    {
        Q_EMIT AreaSelectionRequested(hit.Key);
    }
    else
    {
        Q_EMIT EntitySelectionRequested(hit.Key);
    }
}

void WorldMapView::clickAt(QPointF positionPixel)
{
    const QList<WorldMapHit> hits = PickAt(positionPixel);
    if (hits.isEmpty() == true)
    {
        Q_EMIT SelectionClearRequested();
        return;
    }
    if (hits.size() == 1)
    {
        chooseHit(hits.first());
        return;
    }
    showPickMenu(hits, positionPixel);
}

void WorldMapView::showPickMenu(const QList<WorldMapHit>& hits, QPointF positionPixel)
{
    if (mPickMenuOrNull != nullptr)
    {
        // WA_DeleteOnClose deletes it; its destroyed connection clears the pointer.
        mPickMenuOrNull->close();
    }
    QMenu* menu = new QMenu(this);
    mPickMenuOrNull = menu;
    menu->setObjectName(QStringLiteral("worldMapPickMenu"));
    menu->setAttribute(Qt::WA_DeleteOnClose);
    menu->setToolTipsVisible(false);
    QAction* title = menu->addSection(QStringLiteral("%1 overlapping").arg(hits.size()));
    static_cast<void>(title);
    for (const WorldMapHit& hit : hits)
    {
        QAction* action = menu->addAction(QStringLiteral("%1 · %2").arg(GetWorldMapLayerName(hit.Layer), hit.Name));
        action->setObjectName(QStringLiteral("worldMapPick:") + hit.Key);
        connect(action, &QAction::triggered, this, [this, hit]() { chooseHit(hit); });
    }
    connect(menu, &QObject::destroyed, this, [this, menu]() {
        if (mPickMenuOrNull == menu)
        {
            mPickMenuOrNull = nullptr;
        }
    });
    menu->popup(mapToGlobal(positionPixel.toPoint()));
}

void WorldMapView::zoomAround(QPointF positionPixel, float64 factor)
{
    const QPointF anchorPlan = MapToPlan(positionPixel);
    ViewState state = mView;
    state.MetresPerPixel =
        math::Clamp(mView.MetresPerPixel * factor, MINIMUM_METRES_PER_PIXEL, MAXIMUM_METRES_PER_PIXEL);
    const QPointF halfSize(width() * 0.5, height() * 0.5);
    state.CenterPlan = anchorPlan - (positionPixel - halfSize) * state.MetresPerPixel;
    SetViewState(state);
}

void WorldMapView::mousePressEvent(QMouseEvent* event)
{
    setFocus(Qt::MouseFocusReason);
    mPressPixel = event->position();
    mLastPixel = mPressPixel;
    mGestureDeltaPlan = {};
    if (event->button() == Qt::MiddleButton)
    {
        mGesture = Gesture::Pan;
    }
    else if (event->button() == Qt::LeftButton)
    {
        mGesture = mTool == Tool::OutlineArea && mCanEdit == true ? Gesture::Outline : Gesture::Pending;
    }
    else
    {
        QWidget::mousePressEvent(event);
        return;
    }
    event->accept();
}

void WorldMapView::mouseMoveEvent(QMouseEvent* event)
{
    const QPointF position = event->position();
    if (mGesture == Gesture::Pending)
    {
        const QPointF travel = position - mPressPixel;
        if (math::Sqrt(travel.x() * travel.x() + travel.y() * travel.y()) < DRAG_THRESHOLD_PIXELS)
        {
            return;
        }
        bool isOnSelection = false;
        for (const WorldMapHit& hit : PickAt(mPressPixel))
        {
            isOnSelection =
                isOnSelection == true || (hit.HitKind == WorldMapHit::Kind::Feature && hit.Key == mSelectedEntity);
        }
        if (isOnSelection == true && mCanEdit == true)
        {
            mGesture = Gesture::Move;
            mGestureKey = mSelectedEntity;
        }
        else
        {
            mGesture = Gesture::Pan;
        }
    }
    switch (mGesture)
    {
        case Gesture::Pan: {
            ViewState state = mView;
            state.CenterPlan -= (position - mLastPixel) * mView.MetresPerPixel;
            SetViewState(state);
            break;
        }
        case Gesture::Move:
            mGestureDeltaPlan = (position - mPressPixel) * mView.MetresPerPixel;
            update();
            break;
        case Gesture::Outline:
            update();
            break;
        case Gesture::None:
        case Gesture::Pending:
            break;
    }
    mLastPixel = position;
}

void WorldMapView::mouseReleaseEvent(QMouseEvent* event)
{
    const Gesture gesture = mGesture;
    const QString key = mGestureKey;
    const QPointF delta = mGestureDeltaPlan;
    const QPointF press = mPressPixel;
    mGesture = Gesture::None;
    mGestureKey.clear();
    mGestureDeltaPlan = {};
    switch (gesture)
    {
        case Gesture::Pending:
            clickAt(event->position());
            break;
        case Gesture::Move:
            if (delta.isNull() == false)
            {
                Q_EMIT MoveRequested(key, delta);
            }
            break;
        case Gesture::Outline: {
            const QRectF boundsPlan = QRectF(MapToPlan(press), MapToPlan(event->position())).normalized();
            if (boundsPlan.width() >= MIN_WORLD_MAP_AREA_SIDE_METRES &&
                boundsPlan.height() >= MIN_WORLD_MAP_AREA_SIDE_METRES)
            {
                Q_EMIT AreaOutlined(boundsPlan);
            }
            break;
        }
        case Gesture::Pan:
        case Gesture::None:
            break;
    }
    update();
    event->accept();
}

void WorldMapView::wheelEvent(QWheelEvent* event)
{
    const float64 notches = event->angleDelta().y() / WHEEL_NOTCH_DELTA;
    if (notches == 0)
    {
        return;
    }
    zoomAround(event->position(), math::Pow(ZOOM_STEP, -notches));
    event->accept();
}

void WorldMapView::keyPressEvent(QKeyEvent* event)
{
    ViewState state = mView;
    const float64 panX = width() * KEY_PAN_FRACTION * mView.MetresPerPixel;
    const float64 panZ = height() * KEY_PAN_FRACTION * mView.MetresPerPixel;
    const QPointF center(width() * 0.5, height() * 0.5);
    switch (event->key())
    {
        case Qt::Key_Escape:
            if (mGesture != Gesture::None)
            {
                cancelGesture();
            }
            else if (mTool != Tool::Select)
            {
                SetTool(Tool::Select);
            }
            else
            {
                Q_EMIT SelectionClearRequested();
            }
            break;
        case Qt::Key_Left:
            state.CenterPlan.rx() -= panX;
            SetViewState(state);
            break;
        case Qt::Key_Right:
            state.CenterPlan.rx() += panX;
            SetViewState(state);
            break;
        case Qt::Key_Up:
            state.CenterPlan.ry() -= panZ;
            SetViewState(state);
            break;
        case Qt::Key_Down:
            state.CenterPlan.ry() += panZ;
            SetViewState(state);
            break;
        case Qt::Key_Plus:
        case Qt::Key_Equal:
            zoomAround(center, 1 / ZOOM_STEP);
            break;
        case Qt::Key_Minus:
            zoomAround(center, ZOOM_STEP);
            break;
        case Qt::Key_Home:
            FrameAll();
            break;
        case Qt::Key_F:
            static_cast<void>(FrameSelection());
            break;
        default:
            QWidget::keyPressEvent(event);
            return;
    }
    event->accept();
}

void WorldMapView::contextMenuEvent(QContextMenuEvent* event)
{
    cancelGesture();
    const QPointF positionPixel = event->pos();
    const QPointF positionPlan = MapToPlan(positionPixel);
    const QList<WorldMapHit> hits = PickAt(positionPixel);
    QMenu* menu = new QMenu(this);
    menu->setObjectName(QStringLiteral("worldMapContextMenu"));
    menu->setAttribute(Qt::WA_DeleteOnClose);
    QAction* walk = menu->addAction(GetEditorIcon(EditorIcon::Player), QStringLiteral("Walk Here"));
    walk->setObjectName(QStringLiteral("worldMapWalkHere"));
    walk->setStatusTip(QStringLiteral("Explore from the nearest walkable place with the World's First Person Player. "
                                      "The player's spawn does not move."));
    connect(walk, &QAction::triggered, this, [this, positionPlan]() { Q_EMIT WalkRequested(positionPlan); });
    QRectF showBounds = GetVisiblePlan();
    for (const WorldMapHit& hit : hits)
    {
        if (hit.HitKind != WorldMapHit::Kind::Area)
        {
            continue;
        }
        for (const WorldMapArea& area : mAreas)
        {
            if (area.Id != hit.Key)
            {
                continue;
            }
            showBounds = area.BoundsPlan;
            menu->addSeparator();
            QAction* rename = menu->addAction(QStringLiteral("Rename %1…").arg(area.Name));
            rename->setObjectName(QStringLiteral("worldMapRenameArea"));
            rename->setEnabled(mCanEdit);
            connect(rename, &QAction::triggered, this, [this, id = area.Id]() { Q_EMIT AreaRenameRequested(id); });
            QAction* remove = menu->addAction(QStringLiteral("Delete %1").arg(area.Name));
            remove->setObjectName(QStringLiteral("worldMapDeleteArea"));
            remove->setEnabled(mCanEdit);
            connect(remove, &QAction::triggered, this, [this, id = area.Id]() { Q_EMIT AreaDeleteRequested(id); });
        }
        break;
    }
    menu->addSeparator();
    QAction* show = menu->addAction(QStringLiteral("Show in 3D"));
    show->setObjectName(QStringLiteral("worldMapShowIn3D"));
    connect(show, &QAction::triggered, this, [this, showBounds]() { Q_EMIT ShowIn3DRequested(showBounds); });
    QAction* frame = menu->addAction(GetEditorIcon(EditorIcon::FrameAll), QStringLiteral("Frame All"));
    connect(frame, &QAction::triggered, this, &WorldMapView::FrameAll);
    menu->popup(event->globalPos());
    event->accept();
}

void WorldMapView::resizeEvent(QResizeEvent* event)
{
    // The view keeps its centre and scale; the last summary stays drawn at its own extent until the new one is ready.
    QWidget::resizeEvent(event);
    scheduleSummary();
}

void WorldMapView::showEvent(QShowEvent* event)
{
    QWidget::showEvent(event);
    if (mSummary.IsEmpty() == true || IsSummaryStale() == true ||
        GetVisiblePlan().intersected(mSummary.BoundsPlan) != GetVisiblePlan())
    {
        scheduleSummary();
    }
}

void WorldMapView::hideEvent(QHideEvent* event)
{
    cancelGesture();
    CancelSummary();
    QWidget::hideEvent(event);
}

void WorldMapView::paintEvent(QPaintEvent* event)
{
    static_cast<void>(event);
    QPainter painter(this);
    painter.fillRect(rect(), GetCanvasColour(design::ThemeColour::SurfaceViewport));
    painter.setRenderHint(QPainter::Antialiasing, true);
    paintGround(painter);
    paintGrid(painter);
    paintAreas(painter);
    paintFeatures(painter);
    paintGesture(painter);
    paintCompass(painter);
    paintScale(painter);
    paintLegend(painter);
    if (hasFocus() == true)
    {
        painter.setPen(QPen(GetCanvasColour(design::ThemeColour::AccentPrimary), THIN_PEN_PIXELS));
        painter.setBrush(Qt::NoBrush);
        painter.drawRect(QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5));
    }
}

void WorldMapView::paintGround(QPainter& inoutPainter) const
{
    if (mLayers[static_cast<usize>(WorldMapLayer::Ground)] == false || mSummaryImage.isNull() == true)
    {
        return;
    }
    const QRectF target = mapRectFromPlan(mSummary.BoundsPlan);
    inoutPainter.save();
    inoutPainter.setRenderHint(QPainter::SmoothPixmapTransform, false);
    // Hatching marks samples no terrain covers; covered samples are opaque and hide it.
    inoutPainter.fillRect(target, MakeMissingBrush());
    inoutPainter.drawImage(target, mSummaryImage);
    if (IsSummaryStale() == true)
    {
        QPen stale(GetCanvasColour(design::ThemeColour::StatusWarning), SELECTED_PEN_PIXELS, Qt::DashLine);
        inoutPainter.setPen(stale);
        inoutPainter.setBrush(Qt::NoBrush);
        inoutPainter.drawRect(target);
    }
    inoutPainter.restore();
}

void WorldMapView::paintGrid(QPainter& inoutPainter) const
{
    const WorldMapScaleBar spacing = ChooseWorldMapScaleBar(mView.MetresPerPixel, GRID_TARGET_PIXELS);
    if (spacing.LengthMetres <= 0)
    {
        return;
    }
    const QRectF visible = GetVisiblePlan();
    const float64 step = spacing.LengthMetres;
    const float64 firstX = math::Ceil(visible.left() / step) * step;
    const float64 firstZ = math::Ceil(visible.top() / step) * step;
    if ((visible.width() / step) > MAX_GRID_LINES || (visible.height() / step) > MAX_GRID_LINES)
    {
        return;
    }
    inoutPainter.save();
    inoutPainter.setPen(QPen(GetCanvasColour(design::ThemeColour::GridMinor), THIN_PEN_PIXELS));
    const int32 columns = static_cast<int32>(math::Floor((visible.right() - firstX) / step));
    const int32 rows = static_cast<int32>(math::Floor((visible.bottom() - firstZ) / step));
    for (int32 column = 0; column <= columns; ++column)
    {
        const float64 x = firstX + static_cast<float64>(column) * step;
        const float64 pixelX = MapFromPlan(QPointF(x, 0)).x();
        inoutPainter.drawLine(QPointF(pixelX, 0), QPointF(pixelX, height()));
    }
    for (int32 row = 0; row <= rows; ++row)
    {
        const float64 z = firstZ + static_cast<float64>(row) * step;
        const float64 pixelY = MapFromPlan(QPointF(0, z)).y();
        inoutPainter.drawLine(QPointF(0, pixelY), QPointF(width(), pixelY));
    }
    // World axes: the X axis (Z = 0) in the X colour and the Z axis (X = 0) in the Z colour.
    const QPointF originPixel = MapFromPlan(QPointF(0, 0));
    inoutPainter.setPen(QPen(GetCanvasColour(design::ThemeColour::AxisX), THIN_PEN_PIXELS));
    inoutPainter.drawLine(QPointF(0, originPixel.y()), QPointF(width(), originPixel.y()));
    inoutPainter.setPen(QPen(GetCanvasColour(design::ThemeColour::AxisZ), THIN_PEN_PIXELS));
    inoutPainter.drawLine(QPointF(originPixel.x(), 0), QPointF(originPixel.x(), height()));
    inoutPainter.restore();
}

void WorldMapView::paintAreas(QPainter& inoutPainter) const
{
    if (mLayers[static_cast<usize>(WorldMapLayer::Areas)] == false)
    {
        return;
    }
    const QColor colour = GetLayerColour(WorldMapLayer::Areas);
    const QColor selected = GetCanvasColour(design::ThemeColour::SelectionAmber);
    inoutPainter.save();
    for (const WorldMapArea& area : mAreas)
    {
        const QRectF bounds = mapRectFromPlan(area.BoundsPlan);
        const bool isSelected = area.Id == mSelectedArea;
        QColor fill = isSelected == true ? selected : colour;
        fill.setAlpha(AREA_FILL_ALPHA);
        inoutPainter.setBrush(fill);
        inoutPainter.setPen(QPen(isSelected == true ? selected : colour,
                                 isSelected == true ? SELECTED_PEN_PIXELS : THIN_PEN_PIXELS,
                                 Qt::DashLine));
        inoutPainter.drawRect(bounds);
        inoutPainter.setPen(isSelected == true ? selected : colour);
        inoutPainter.drawText(bounds.topLeft() + QPointF(design::SPACING_EXTRA_SMALL, fontMetrics().ascent() + 2),
                              area.Name);
    }
    inoutPainter.restore();
}

void WorldMapView::paintFeatures(QPainter& inoutPainter) const
{
    const QColor selectedColour = GetCanvasColour(design::ThemeColour::SelectionAmber);
    const QColor labelColour = GetCanvasColour(design::ThemeColour::TextHud);
    const bool shouldLabelAll = mView.MetresPerPixel <= LABEL_ALL_METRES_PER_PIXEL;
    inoutPainter.save();
    // Footprints first, so markers and labels stay readable on top.
    for (const bool isMarkerPass : {false, true})
    {
        for (const WorldMapFeature& feature : mFeatures)
        {
            if (mLayers[static_cast<usize>(feature.Layer)] == false)
            {
                continue;
            }
            const bool isSelected = feature.Key == mSelectedEntity;
            const QPointF offsetPlan =
                mGesture == Gesture::Move && feature.Key == mGestureKey ? mGestureDeltaPlan : QPointF();
            QColor colour = GetLayerColour(feature.Layer);
            if (feature.IsHidden == true)
            {
                colour.setAlpha(HIDDEN_ALPHA);
            }
            const Qt::PenStyle style = feature.IsHidden == true ? Qt::DashLine : Qt::SolidLine;
            if (isMarkerPass == false)
            {
                if (feature.FootprintPlan.isNull() == true)
                {
                    continue;
                }
                QColor fill = colour;
                fill.setAlpha(FOOTPRINT_FILL_ALPHA);
                inoutPainter.setBrush(fill);
                inoutPainter.setPen(QPen(isSelected == true ? selectedColour : colour,
                                         isSelected == true ? SELECTED_PEN_PIXELS : THIN_PEN_PIXELS,
                                         style));
                inoutPainter.drawRect(mapRectFromPlan(feature.FootprintPlan.translated(offsetPlan)));
                for (const QList<QPointF>& guidePlan : feature.GuidesPlan)
                {
                    QPolygonF guidePixel;
                    for (const QPointF pointPlan : guidePlan)
                    {
                        guidePixel.append(MapFromPlan(pointPlan + offsetPlan));
                    }
                    inoutPainter.drawPolyline(guidePixel);
                }
                continue;
            }
            const QPointF positionPixel = MapFromPlan(feature.PositionPlan + offsetPlan);
            inoutPainter.setBrush(colour);
            inoutPainter.setPen(QPen(isSelected == true ? selectedColour : colour.darker(),
                                     isSelected == true ? SELECTED_PEN_PIXELS : THIN_PEN_PIXELS,
                                     style));
            inoutPainter.drawPath(
                MakeMarkerPath(feature.Layer, positionPixel, MARKER_RADIUS_PIXELS, feature.FacingPlan));
            if (isSelected == true || shouldLabelAll == true)
            {
                inoutPainter.setPen(isSelected == true ? selectedColour : labelColour);
                inoutPainter.drawText(positionPixel + QPointF(MARKER_RADIUS_PIXELS + design::SPACING_EXTRA_SMALL,
                                                              fontMetrics().ascent() * 0.5),
                                      feature.Name);
            }
        }
    }
    inoutPainter.restore();
}

void WorldMapView::paintGesture(QPainter& inoutPainter) const
{
    if (mGesture != Gesture::Outline)
    {
        return;
    }
    inoutPainter.save();
    inoutPainter.setPen(QPen(GetCanvasColour(design::ThemeColour::SelectionAmber), SELECTED_PEN_PIXELS, Qt::DashLine));
    inoutPainter.setBrush(Qt::NoBrush);
    const QRectF outline = QRectF(mPressPixel, mLastPixel).normalized();
    inoutPainter.drawRect(outline);
    const QRectF outlinePlan = QRectF(MapToPlan(mPressPixel), MapToPlan(mLastPixel)).normalized();
    inoutPainter.drawText(outline.bottomLeft() + QPointF(0, fontMetrics().height()),
                          QStringLiteral("%1 × %2").arg(FormatWorldMapLength(outlinePlan.width()),
                                                        FormatWorldMapLength(outlinePlan.height())));
    inoutPainter.restore();
}

void WorldMapView::paintCompass(QPainter& inoutPainter) const
{
    const QPointF tip(width() - design::SPACING_LARGE - SWATCH_PIXELS, design::SPACING_LARGE);
    const QPointF base = tip + QPointF(0, COMPASS_LENGTH_PIXELS);
    inoutPainter.save();
    const QColor colour = GetCanvasColour(design::ThemeColour::TextHud);
    inoutPainter.setPen(QPen(colour, SELECTED_PEN_PIXELS));
    inoutPainter.drawLine(base, tip);
    QPainterPath head;
    head.moveTo(tip);
    head.lineTo(tip + QPointF(-SWATCH_PIXELS * 0.5, SWATCH_PIXELS));
    head.lineTo(tip + QPointF(SWATCH_PIXELS * 0.5, SWATCH_PIXELS));
    head.closeSubpath();
    inoutPainter.setBrush(colour);
    inoutPainter.drawPath(head);
    inoutPainter.drawText(
        QRectF(base.x() - design::SPACING_LARGE, base.y(), design::SPACING_LARGE * 2, fontMetrics().height()),
        Qt::AlignCenter,
        QStringLiteral("N"));
    inoutPainter.restore();
}

void WorldMapView::paintScale(QPainter& inoutPainter) const
{
    const WorldMapScaleBar bar = ChooseWorldMapScaleBar(mView.MetresPerPixel, SCALE_BAR_MAXIMUM_PIXELS);
    if (bar.LengthPixels <= 0)
    {
        return;
    }
    const float64 right = width() - design::SPACING_LARGE;
    const float64 bottom = height() - design::SPACING_LARGE;
    const QPointF start(right - bar.LengthPixels, bottom);
    const QPointF end(right, bottom);
    inoutPainter.save();
    const QColor colour = GetCanvasColour(design::ThemeColour::TextHud);
    inoutPainter.setPen(QPen(colour, SELECTED_PEN_PIXELS));
    inoutPainter.drawLine(start, end);
    inoutPainter.drawLine(start, start - QPointF(0, design::SPACING_EXTRA_SMALL));
    inoutPainter.drawLine(end, end - QPointF(0, design::SPACING_EXTRA_SMALL));
    inoutPainter.drawText(QRectF(start.x(),
                                 start.y() - design::SPACING_EXTRA_SMALL - fontMetrics().height(),
                                 bar.LengthPixels,
                                 fontMetrics().height()),
                          Qt::AlignCenter,
                          FormatWorldMapLength(bar.LengthMetres));
    inoutPainter.restore();
}

void WorldMapView::paintLegend(QPainter& inoutPainter) const
{
    struct LegendRow final
    {
        WorldMapLayer Layer;
        bool IsPresent = false;
    };
    QList<LegendRow> rows;
    for (const WorldMapLayer layer : {WorldMapLayer::Terrain,
                                      WorldMapLayer::Objects,
                                      WorldMapLayer::Lights,
                                      WorldMapLayer::Players,
                                      WorldMapLayer::Other,
                                      WorldMapLayer::Areas})
    {
        bool isPresent = layer == WorldMapLayer::Areas && mAreas.isEmpty() == false;
        for (const WorldMapFeature& feature : mFeatures)
        {
            isPresent = isPresent == true || feature.Layer == layer;
        }
        if (isPresent == true && mLayers[static_cast<usize>(layer)] == true)
        {
            rows.append({ .Layer = layer, .IsPresent = true });
        }
    }
    const bool hasGround = mLayers[static_cast<usize>(WorldMapLayer::Ground)] == true && mSummary.IsEmpty() == false;
    const int32 lineHeight = fontMetrics().height();
    const int32 lineCount = static_cast<int32>(rows.size()) + (hasGround == true ? 2 : 0);
    if (lineCount == 0)
    {
        return;
    }
    const QRectF panel(design::SPACING_SMALL,
                       height() - design::SPACING_SMALL - lineCount * lineHeight - design::SPACING_SMALL,
                       RAMP_WIDTH_PIXELS + LEGEND_LABEL_WIDTH_PIXELS,
                       lineCount * lineHeight + design::SPACING_SMALL);
    inoutPainter.save();
    QColor background = GetCanvasColour(design::ThemeColour::SurfacePanel);
    background.setAlpha(PANEL_ALPHA);
    inoutPainter.setPen(Qt::NoPen);
    inoutPainter.setBrush(background);
    inoutPainter.drawRoundedRect(panel, design::RADIUS_CONTROL, design::RADIUS_CONTROL);
    QPointF row = panel.topLeft() + QPointF(design::SPACING_EXTRA_SMALL, design::SPACING_EXTRA_SMALL);
    const QColor text = GetCanvasColour(design::ThemeColour::TextHud);
    const auto swatchRect = [&row, lineHeight]() {
        return QRectF(row.x(), row.y() + (lineHeight - SWATCH_PIXELS) * 0.5, SWATCH_PIXELS, SWATCH_PIXELS);
    };
    const auto label = [&inoutPainter, &row, &text, lineHeight](const QString& value) {
        inoutPainter.setPen(text);
        inoutPainter.drawText(
            QRectF(row.x() + SWATCH_PIXELS + design::SPACING_EXTRA_SMALL, row.y(), RAMP_WIDTH_PIXELS * 2, lineHeight),
            Qt::AlignVCenter | Qt::AlignLeft,
            value);
    };
    for (const LegendRow& entry : rows)
    {
        const QColor colour = GetLayerColour(entry.Layer);
        if (entry.Layer == WorldMapLayer::Areas)
        {
            // Areas have no marker: the swatch is their dashed outline.
            QColor fill = colour;
            fill.setAlpha(AREA_FILL_ALPHA);
            inoutPainter.setPen(QPen(colour, THIN_PEN_PIXELS, Qt::DashLine));
            inoutPainter.setBrush(fill);
            inoutPainter.drawRect(swatchRect());
        }
        else
        {
            inoutPainter.setPen(Qt::NoPen);
            inoutPainter.setBrush(colour);
            inoutPainter.drawPath(
                MakeMarkerPath(entry.Layer, swatchRect().center(), LEGEND_MARKER_RADIUS_PIXELS, NORTH_PLAN));
        }
        label(GetWorldMapLayerName(entry.Layer));
        row.ry() += lineHeight;
    }
    if (hasGround == true)
    {
        const QRectF ramp(row.x(), row.y() + (lineHeight - SWATCH_PIXELS) * 0.5, RAMP_WIDTH_PIXELS, SWATCH_PIXELS);
        QLinearGradient gradient(ramp.topLeft(), ramp.topRight());
        gradient.setColorAt(0, QColor::fromRgb(GROUND_LOW));
        gradient.setColorAt(0.5, QColor::fromRgb(GROUND_MIDDLE));
        gradient.setColorAt(1, QColor::fromRgb(GROUND_HIGH));
        inoutPainter.setPen(Qt::NoPen);
        inoutPainter.setBrush(gradient);
        inoutPainter.drawRect(ramp);
        inoutPainter.setPen(text);
        inoutPainter.drawText(
            QRectF(ramp.right() + design::SPACING_EXTRA_SMALL, row.y(), RAMP_WIDTH_PIXELS, lineHeight),
            Qt::AlignVCenter | Qt::AlignLeft,
            QStringLiteral("%1 to %2")
                .arg(FormatWorldMapLength(static_cast<float64>(mSummary.MinimumMetres)),
                     FormatWorldMapLength(static_cast<float64>(mSummary.MaximumMetres))));
        row.ry() += lineHeight;
        inoutPainter.setPen(Qt::NoPen);
        inoutPainter.setBrush(MakeMissingBrush());
        inoutPainter.drawRect(swatchRect());
        label(IsSummaryStale() == true ? QStringLiteral("No terrain · dashed: stale") : QStringLiteral("No terrain"));
    }
    inoutPainter.restore();
}

WorldMapPanel::WorldMapPanel(QWidget* parentOrNull) : QWidget(parentOrNull)
{
    setObjectName(QStringLiteral("worldMapPanel"));
    QVBoxLayout* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(design::SPACING_EXTRA_SMALL);
    QHBoxLayout* tools = new QHBoxLayout;
    tools->setSpacing(design::SPACING_EXTRA_SMALL);
    mView = new WorldMapView(this);
    mLayersButton = new QToolButton(this);
    mLayersButton->setObjectName(QStringLiteral("worldMapLayers"));
    mLayersButton->setText(QStringLiteral("Layers"));
    mLayersButton->setToolTip(QStringLiteral("Show or hide map layers. Hiding a layer changes only this view."));
    mLayersButton->setPopupMode(QToolButton::InstantPopup);
    QMenu* layers = new QMenu(mLayersButton);
    layers->setObjectName(QStringLiteral("worldMapLayerMenu"));
    for (usize index = 0; index < WORLD_MAP_LAYER_COUNT; ++index)
    {
        const WorldMapLayer layer = static_cast<WorldMapLayer>(index);
        QAction* action = layers->addAction(GetWorldMapLayerName(layer));
        action->setObjectName(QStringLiteral("worldMapLayer:") + GetWorldMapLayerKey(layer));
        action->setCheckable(true);
        action->setChecked(mView->GetLayers()[index]);
        connect(action, &QAction::toggled, mView, [this, layer](bool isChecked) {
            mView->SetLayerVisible(layer, isChecked);
        });
        connect(mView, &WorldMapView::LayersChanged, action, [this, action, index]() {
            const QSignalBlocker blocker(action);
            action->setChecked(mView->GetLayers()[index]);
        });
    }
    mLayersButton->setMenu(layers);
    tools->addWidget(mLayersButton);
    mOutlineButton = new QToolButton(this);
    mOutlineButton->setObjectName(QStringLiteral("worldMapOutlineArea"));
    mOutlineButton->setText(QStringLiteral("Outline Area"));
    mOutlineButton->setToolTip(QStringLiteral("Drag on the map to outline a named area. Escape returns to selection."));
    mOutlineButton->setCheckable(true);
    connect(mOutlineButton, &QToolButton::toggled, mView, [this](bool isChecked) {
        mView->SetTool(isChecked == true ? WorldMapView::Tool::OutlineArea : WorldMapView::Tool::Select);
        mView->setFocus(Qt::OtherFocusReason);
    });
    tools->addWidget(mOutlineButton);
    QToolButton* frameAll = new QToolButton(this);
    frameAll->setObjectName(QStringLiteral("worldMapFrameAll"));
    frameAll->setIcon(GetEditorIcon(EditorIcon::FrameAll));
    frameAll->setToolTip(QStringLiteral("Frame everything on the map (Home)"));
    frameAll->setAccessibleName(QStringLiteral("Frame All"));
    connect(frameAll, &QToolButton::clicked, mView, &WorldMapView::FrameAll);
    tools->addWidget(frameAll);
    QToolButton* showIn3D = new QToolButton(this);
    showIn3D->setObjectName(QStringLiteral("worldMapShowExtentIn3D"));
    showIn3D->setText(QStringLiteral("Show in 3D"));
    showIn3D->setToolTip(QStringLiteral("Frame this map extent in the 3D viewport"));
    connect(showIn3D, &QToolButton::clicked, mView, [this]() {
        Q_EMIT mView->ShowIn3DRequested(mView->GetVisiblePlan());
    });
    tools->addWidget(showIn3D);
    tools->addStretch(1);
    layout->addLayout(tools);
    layout->addWidget(mView, 1);
    mCaption = new QLabel(this);
    mCaption->setObjectName(QStringLiteral("worldMapCaption"));
    mCaption->setWordWrap(true);
    mCaption->setTextFormat(Qt::PlainText);
    mCaption->setFont(MakeTypeFont(mCaption->font(), TypeRole::Caption));
    mCaption->setForegroundRole(QPalette::PlaceholderText);
    layout->addWidget(mCaption);
    mStatus = new QLabel(this);
    mStatus->setObjectName(QStringLiteral("worldMapStatus"));
    mStatus->setWordWrap(true);
    mStatus->setTextFormat(Qt::PlainText);
    mStatus->setTextInteractionFlags(Qt::TextSelectableByMouse);
    mStatus->hide();
    layout->addWidget(mStatus);
    connect(mView, &WorldMapView::ViewChanged, this, &WorldMapPanel::updateCaption);
    connect(mView, &WorldMapView::LayersChanged, this, &WorldMapPanel::updateCaption);
    connect(mView, &WorldMapView::SummaryChanged, this, &WorldMapPanel::updateCaption);
    updateCaption();
}

void WorldMapPanel::ShowStatus(const QString& message, bool isFailure)
{
    mStatus->setText(message);
    mStatus->setProperty("visualRole", isFailure == true ? QStringLiteral("danger") : QString());
    mStatus->setVisible(message.isEmpty() == false);
}

QString WorldMapPanel::GetStatus() const
{
    return mStatus->isVisible() == true ? mStatus->text() : QString();
}

void WorldMapPanel::updateCaption()
{
    const WorldMapView::ViewState view = mView->GetViewState();
    const QString caption = QStringLiteral("Centre X %1, Z %2 · %3 per pixel · north up. %4")
                                .arg(FormatWorldMapLength(view.CenterPlan.x()),
                                     FormatWorldMapLength(view.CenterPlan.y()),
                                     FormatWorldMapLength(view.MetresPerPixel),
                                     mView->DescribeSummary());
    if (mCaption->text() != caption)
    {
        mCaption->setText(caption);
    }
    if (mOutlineButton->isChecked() != (mView->GetTool() == WorldMapView::Tool::OutlineArea))
    {
        const QSignalBlocker blocker(mOutlineButton);
        mOutlineButton->setChecked(mView->GetTool() == WorldMapView::Tool::OutlineArea);
    }
}
} // namespace ludus::editor
