#include "internal/habitat_map_view.h"

#include <ludus/foundation/math/scalar.hpp>

#include <QBrush>
#include <QColor>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPainter>
#include <QPolygonF>

namespace ludus::editor
{
namespace
{
namespace math = foundation::math;
namespace procedural = content::procedural;
using foundation::float64;
using foundation::int32;
using foundation::usize;

constexpr int32 MAP_WIDTH = 460;
constexpr int32 MAP_HEIGHT = 360;
constexpr QSize MAP_SIZE(MAP_WIDTH, MAP_HEIGHT);
constexpr float64 MARGIN_PIXELS = 8;
constexpr float64 SITE_RADIUS_PIXELS = 5;
constexpr float64 CURSOR_RADIUS_PIXELS = 7;
constexpr float64 LINE_PIXELS = 2;
constexpr float64 SELECTED_LINE_PIXELS = 4;
constexpr float64 BARRIER_PIXELS = 3;
/// Extra width of the dark edge under red lines, which alone fade into green ground with red-green colour blindness.
constexpr float64 EDGE_PIXELS = 2;
constexpr QRgb REACHABLE_COLOUR = 0xFF3A9C58;
constexpr QRgb DISCONNECTED_COLOUR = 0xFFDE9E36;
constexpr QRgb NO_SPAWN_COLOUR = 0xFF964E5C;
constexpr QRgb UNSUITABLE_COLOUR = 0xFF4A4E56;
constexpr QRgb ROUTE_COLOUR = 0xFF4AAAF5;
constexpr QRgb BLOCKED_COLOUR = 0xFFEC5C5C;
constexpr QRgb BARRIER_COLOUR = 0xFFEE4242;
constexpr QRgb REFUGE_COLOUR = 0xFFFAFAFA;
constexpr QRgb FEEDING_COLOUR = 0xFFFAE260;
constexpr QRgb OUTLINE_COLOUR = 0xFF14161A;
/// Distance in pixels within which a position snaps to the terrain's edge, so a barrier drawn to it leaves no gap.
constexpr float64 EDGE_SNAP_PIXELS = 4;
/// Lightness factors, in percent, of the lowest and highest score.
constexpr int32 DARKEST_PERCENT = 170;
constexpr int32 LIGHTEST_PERCENT = 100;

[[nodiscard]] QColor GetNodeColour(const procedural::HabitatNode& node)
{
    QColor colour = UNSUITABLE_COLOUR;
    switch (node.State)
    {
        case procedural::HabitatNodeState::Unsuitable:
            break;
        case procedural::HabitatNodeState::NoSpawn:
            colour = NO_SPAWN_COLOUR;
            break;
        case procedural::HabitatNodeState::Disconnected:
            colour = DISCONNECTED_COLOUR;
            break;
        case procedural::HabitatNodeState::Reachable:
            colour = REACHABLE_COLOUR;
            break;
    }
    const int32 units = static_cast<int32>(node.Score.Units);
    const int32 fullScore = static_cast<int32>(procedural::HABITAT_SCORE_UNITS);
    return colour.darker(DARKEST_PERCENT - ((DARKEST_PERCENT - LIGHTEST_PERCENT) * units / fullScore));
}
} // namespace

HabitatMapView::HabitatMapView(QWidget* parentOrNull) : QWidget(parentOrNull)
{
    setFocusPolicy(Qt::StrongFocus);
    setMinimumSize(MAP_SIZE / 2);
    setToolTip(
        QStringLiteral("Green ground reaches a refuge, hatched orange does not, red is a no-spawn region and grey "
                       "is unsuitable; darker ground scores lower. North is up."));
    setAccessibleName(QStringLiteral("Habitat map"));
}

QSize HabitatMapView::sizeHint() const
{
    return MAP_SIZE;
}

void HabitatMapView::SetResult(const HabitatPlanningResult* resultOrNull, usize species)
{
    const bool wasEmpty = mResultOrNull == nullptr;
    mResultOrNull = resultOrNull;
    mSpecies = species;
    mSite = procedural::HABITAT_NO_INDEX;
    mCorridor = procedural::HABITAT_NO_INDEX;
    mIsDrawing = false;
    rebuildImage();
    if (wasEmpty == true && resultOrNull != nullptr)
    {
        const procedural::HabitatLattice& lattice = resultOrNull->Plan.GetLattice();
        mCursor = lattice.GetSamplePosition(lattice.GetNodeSample(lattice.GetNodeCount() / 2));
    }
    update();
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): site, then corridor, as the plan lists them.
void HabitatMapView::SetSelection(usize site, usize corridor)
{
    mSite = site;
    mCorridor = corridor;
    update();
}

void HabitatMapView::SetTool(HabitatMapTool tool)
{
    mTool = tool;
    mIsDrawing = false;
    update();
}

QRectF HabitatMapView::getMapRectangle() const
{
    const QRectF available = QRectF(rect()).adjusted(MARGIN_PIXELS, MARGIN_PIXELS, -MARGIN_PIXELS, -MARGIN_PIXELS);
    if (mResultOrNull == nullptr)
    {
        return available;
    }
    const procedural::HabitatLattice& lattice = mResultOrNull->Plan.GetLattice();
    const float64 width =
        static_cast<float64>(lattice.Domain.Maximum.X - lattice.Domain.Minimum.X) * lattice.SampleSpacingXMetres;
    const float64 depth =
        static_cast<float64>(lattice.Domain.Maximum.Z - lattice.Domain.Minimum.Z) * lattice.SampleSpacingZMetres;
    const QSizeF size = QSizeF(width, depth).scaled(available.size(), Qt::KeepAspectRatio);
    QRectF map(QPointF(0, 0), size);
    map.moveCenter(available.center());
    return map;
}

procedural::HabitatPoint HabitatMapView::GetWorldPosition(const QPointF& position) const
{
    if (mResultOrNull == nullptr)
    {
        return {};
    }
    const procedural::HabitatLattice& lattice = mResultOrNull->Plan.GetLattice();
    const procedural::HabitatPoint first = lattice.GetSamplePosition(lattice.Domain.Minimum);
    const procedural::HabitatPoint last = lattice.GetSamplePosition(lattice.Domain.Maximum);
    const QRectF map = getMapRectangle();
    const float64 u = map.width() > 0 ? (position.x() - map.left()) / map.width() : 0;
    const float64 v = map.height() > 0 ? (position.y() - map.top()) / map.height() : 0;
    return
    {
        .XMetres = first.XMetres + ((last.XMetres - first.XMetres) * u),
        .ZMetres = first.ZMetres + ((last.ZMetres - first.ZMetres) * v),
    };
}

QPointF HabitatMapView::GetWidgetPosition(const procedural::HabitatPoint& positionMetres) const
{
    if (mResultOrNull == nullptr)
    {
        return {};
    }
    const procedural::HabitatLattice& lattice = mResultOrNull->Plan.GetLattice();
    const procedural::HabitatPoint first = lattice.GetSamplePosition(lattice.Domain.Minimum);
    const procedural::HabitatPoint last = lattice.GetSamplePosition(lattice.Domain.Maximum);
    const QRectF map = getMapRectangle();
    return {map.left() + (map.width() * (positionMetres.XMetres - first.XMetres) / (last.XMetres - first.XMetres)),
            map.top() + (map.height() * (positionMetres.ZMetres - first.ZMetres) / (last.ZMetres - first.ZMetres))};
}

QPointF HabitatMapView::clampToMap(const QPointF& position) const
{
    const QRectF map = getMapRectangle();
    const auto snap = // ludus-style: inferred-type: closure
                      // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the value, then its bounds, as in Clamp.
        [](float64 value, float64 minimum, float64 maximum) {
            if (value < minimum + EDGE_SNAP_PIXELS)
            {
                return minimum;
            }
            return value > maximum - EDGE_SNAP_PIXELS ? maximum : value;
        };
    return {snap(position.x(), map.left(), map.right()), snap(position.y(), map.top(), map.bottom())};
}

void HabitatMapView::rebuildImage()
{
    mImage = QImage();
    mDisconnectedMask = QImage();
    if (mResultOrNull == nullptr || mSpecies >= mResultOrNull->Plan.GetSpecies().GetSize())
    {
        return;
    }
    const procedural::HabitatLattice& lattice = mResultOrNull->Plan.GetLattice();
    const foundation::BorrowedView<const procedural::HabitatNode> nodes = mResultOrNull->Plan.GetNodes(mSpecies);
    QImage image(static_cast<int32>(lattice.Columns), static_cast<int32>(lattice.Rows), QImage::Format_RGB32);
    QImage mask(image.size(), QImage::Format_ARGB32_Premultiplied);
    mask.fill(Qt::transparent);
    bool hasDisconnected = false;
    for (usize node = 0; node < nodes.GetSize(); ++node)
    {
        const QPoint pixel(static_cast<int32>(node % lattice.Columns), static_cast<int32>(node / lattice.Columns));
        image.setPixelColor(pixel, GetNodeColour(nodes[node]));
        if (nodes[node].State == procedural::HabitatNodeState::Disconnected)
        {
            mask.setPixelColor(pixel, Qt::black);
            hasDisconnected = true;
        }
    }
    mImage = foundation::Move(image);
    if (hasDisconnected == true)
    {
        mDisconnectedMask = foundation::Move(mask);
    }
}

// Orange and green ground look alike with red-green colour blindness, more so because darkness shows the score, so
// ground that reaches no refuge is hatched too. Thanks to Rune Madsen, "Color schemes", Programming Design Systems,
// section "Hue", https://programmingdesignsystems.com/color/color-schemes/index.html : a scheme for instructional use
// should not rely on hue alone. The chapter suggests lightness, which shows the score here, so a pattern takes its
// place.
void HabitatMapView::drawDisconnected(QPainter& inoutPainter, const QRectF& ground) const
{
    if (mDisconnectedMask.isNull() == true)
    {
        return;
    }
    const float64 ratio = devicePixelRatioF();
    QImage hatching(size() * ratio, QImage::Format_ARGB32_Premultiplied);
    if (hatching.isNull() == true)
    {
        return;
    }
    hatching.setDevicePixelRatio(ratio);
    hatching.fill(Qt::transparent);
    QPainter painter(&hatching);
    painter.drawImage(ground, mDisconnectedMask);
    painter.setCompositionMode(QPainter::CompositionMode_SourceIn);
    painter.fillRect(rect(), QBrush(QColor(OUTLINE_COLOUR), Qt::BDiagPattern));
    painter.end();
    inoutPainter.drawImage(QPointF(0, 0), hatching);
}

void HabitatMapView::drawConstraints(QPainter& inoutPainter) const
{
    const procedural::HabitatRecipe& recipe = mResultOrNull->Planner.GetRecipe();
    const std::string_view species = recipe.Species[mSpecies].Id.GetView();
    const auto isListed = // ludus-style: inferred-type: closure
        [species](const foundation::Array<procedural::BiomeIdentifier>& listed) {
            bool isFound = listed.IsEmpty();
            for (const procedural::BiomeIdentifier& id : listed)
            {
                isFound = isFound == true || id.GetView() == species;
            }
            return isFound;
        };
    inoutPainter.setBrush(Qt::NoBrush);
    inoutPainter.setPen(QPen(QColor(NO_SPAWN_COLOUR).lighter(), LINE_PIXELS, Qt::DashLine));
    for (const procedural::HabitatNoSpawnRegion& region : recipe.NoSpawn)
    {
        if (isListed(region.Species) == true)
        {
            inoutPainter.drawRect(
                QRectF(GetWidgetPosition({ .XMetres = region.MinimumXMetres, .ZMetres = region.MinimumZMetres }),
                       GetWidgetPosition({ .XMetres = region.MaximumXMetres, .ZMetres = region.MaximumZMetres })));
        }
    }
    for (const procedural::HabitatBarrier& barrier : recipe.Barriers)
    {
        if (isListed(barrier.Species) == false)
        {
            continue;
        }
        QPolygonF line;
        for (const procedural::HabitatPoint& point : barrier.Points)
        {
            line.append(GetWidgetPosition(point));
        }
        inoutPainter.setPen(QPen(QColor(OUTLINE_COLOUR), BARRIER_PIXELS + EDGE_PIXELS));
        inoutPainter.drawPolyline(line);
        inoutPainter.setPen(QPen(QColor(BARRIER_COLOUR), BARRIER_PIXELS));
        inoutPainter.drawPolyline(line);
    }
}

void HabitatMapView::drawRoute(QPainter& inoutPainter, const procedural::HabitatRoute& route) const
{
    QPolygonF line;
    for (const content::terrain::TerrainSampleAddress& node : route.Nodes)
    {
        line.append(GetWidgetPosition(mResultOrNull->Plan.GetLattice().GetSamplePosition(node)));
    }
    inoutPainter.drawPolyline(line);
}

void HabitatMapView::drawPlan(QPainter& inoutPainter) const
{
    const procedural::HabitatPlan& plan = mResultOrNull->Plan;
    inoutPainter.setBrush(Qt::NoBrush);
    for (usize i = 0; i < plan.GetCorridors().GetSize(); ++i)
    {
        const procedural::HabitatCorridor& corridor = plan.GetCorridors()[i];
        if (corridor.Species != mSpecies)
        {
            continue;
        }
        const float64 width = i == mCorridor ? SELECTED_LINE_PIXELS : LINE_PIXELS;
        inoutPainter.setPen(QPen(QColor(OUTLINE_COLOUR), width + EDGE_PIXELS));
        drawRoute(inoutPainter, corridor.BlockedRoute);
        inoutPainter.setPen(QPen(QColor(BLOCKED_COLOUR), width, Qt::DotLine));
        drawRoute(inoutPainter, corridor.BlockedRoute);
        // A route that is too long is still drawn, dashed, so its length can be judged.
        inoutPainter.setPen(
            QPen(QColor(ROUTE_COLOUR),
                 width,
                 corridor.Status == procedural::HabitatCorridorStatus::Unresolved ? Qt::DashLine : Qt::SolidLine));
        drawRoute(inoutPainter, corridor.Route);
    }
    for (usize i = 0; i < plan.GetSites().GetSize(); ++i)
    {
        const procedural::HabitatSite& site = plan.GetSites()[i];
        if (site.Species != mSpecies)
        {
            continue;
        }
        const bool isRefuge = plan.GetRules()[site.Rule].Kind == procedural::HabitatSiteKind::Refuge;
        const QPointF centre = GetWidgetPosition(site.PositionMetres);
        const float64 radius = i == mSite ? 2 * SITE_RADIUS_PIXELS : SITE_RADIUS_PIXELS;
        inoutPainter.setPen(QPen(QColor(OUTLINE_COLOUR), site.IsAuthored == true ? BARRIER_PIXELS : 1));
        inoutPainter.setBrush(QColor(isRefuge == true ? REFUGE_COLOUR : FEEDING_COLOUR));
        // Refuges are squares and feeding sites circles, so the kinds differ without colour.
        if (isRefuge == true)
        {
            inoutPainter.drawRect(QRectF(centre.x() - radius, centre.y() - radius, 2 * radius, 2 * radius));
        }
        else
        {
            inoutPainter.drawEllipse(centre, radius, radius);
        }
    }
}

void HabitatMapView::paintEvent(QPaintEvent* /*event*/)
{
    QPainter painter(this);
    painter.fillRect(rect(), palette().base());
    if (mImage.isNull() == true)
    {
        painter.setPen(palette().color(QPalette::PlaceholderText));
        painter.drawText(rect(),
                         static_cast<int>(Qt::AlignCenter) | static_cast<int>(Qt::TextWordWrap),
                         QStringLiteral("Choose a recipe and a terrain, then choose Plan."));
        return;
    }
    const procedural::HabitatLattice& lattice = mResultOrNull->Plan.GetLattice();
    const procedural::HabitatPoint first = lattice.GetSamplePosition(lattice.First);
    const float64 halfX = lattice.SampleSpacingXMetres * static_cast<float64>(lattice.Stride) * 0.5;
    const float64 halfZ = lattice.SampleSpacingZMetres * static_cast<float64>(lattice.Stride) * 0.5;
    const QPointF topLeft = GetWidgetPosition({ .XMetres = first.XMetres - halfX, .ZMetres = first.ZMetres - halfZ });
    const QPointF bottomRight = GetWidgetPosition(
    {
        .XMetres = first.XMetres + (halfX * ((2.0 * lattice.Columns) - 1)),
        .ZMetres = first.ZMetres + (halfZ * ((2.0 * lattice.Rows) - 1)),
    });
    painter.setClipRect(getMapRectangle());
    const QRectF ground(topLeft, bottomRight);
    painter.drawImage(ground, mImage);
    drawDisconnected(painter, ground);
    painter.setRenderHint(QPainter::Antialiasing);
    drawConstraints(painter);
    // Sites on the border stay whole; the margin around the terrain holds them.
    painter.setClipping(false);
    drawPlan(painter);
    const QPointF cursor = GetWidgetPosition(mCursor);
    if (mIsDrawing == true)
    {
        const QPointF start = GetWidgetPosition(mStart);
        painter.setBrush(Qt::NoBrush);
        painter.setPen(QPen(QColor(BARRIER_COLOUR), LINE_PIXELS, Qt::DashLine));
        if (mTool == HabitatMapTool::Barrier)
        {
            painter.drawLine(start, cursor);
        }
        else
        {
            painter.drawRect(QRectF(start, cursor).normalized());
        }
    }
    painter.setPen(
        QPen(hasFocus() == true ? palette().color(QPalette::Highlight) : QColor(REFUGE_COLOUR), LINE_PIXELS));
    painter.drawLine(cursor - QPointF(CURSOR_RADIUS_PIXELS, 0), cursor + QPointF(CURSOR_RADIUS_PIXELS, 0));
    painter.drawLine(cursor - QPointF(0, CURSOR_RADIUS_PIXELS), cursor + QPointF(0, CURSOR_RADIUS_PIXELS));
}

void HabitatMapView::finishShape()
{
    mIsDrawing = false;
    const procedural::HabitatPoint start = mStart;
    const procedural::HabitatPoint end = mCursor;
    update();
    if (mTool == HabitatMapTool::Barrier)
    {
        Q_EMIT BarrierDrawn(start, end);
    }
    else
    {
        Q_EMIT NoSpawnDrawn(start, end);
    }
}

void HabitatMapView::mousePressEvent(QMouseEvent* event)
{
    if (event->button() != Qt::LeftButton || mImage.isNull() == true)
    {
        QWidget::mousePressEvent(event);
        return;
    }
    mCursor = GetWorldPosition(clampToMap(event->position()));
    update();
    if (mTool == HabitatMapTool::Inspect)
    {
        Q_EMIT Inspected(mCursor);
        return;
    }
    mStart = mCursor;
    mIsDrawing = true;
}

void HabitatMapView::mouseMoveEvent(QMouseEvent* event)
{
    if (mIsDrawing == true && event->buttons().testFlag(Qt::LeftButton) == true)
    {
        mCursor = GetWorldPosition(clampToMap(event->position()));
        update();
    }
}

void HabitatMapView::mouseReleaseEvent(QMouseEvent* event)
{
    if (mIsDrawing == true && event->button() == Qt::LeftButton)
    {
        mCursor = GetWorldPosition(clampToMap(event->position()));
        finishShape();
    }
}

void HabitatMapView::keyPressEvent(QKeyEvent* event)
{
    if (mImage.isNull() == true)
    {
        QWidget::keyPressEvent(event);
        return;
    }
    const procedural::HabitatLattice& lattice = mResultOrNull->Plan.GetLattice();
    const float64 stepX = lattice.SampleSpacingXMetres * static_cast<float64>(lattice.Stride);
    const float64 stepZ = lattice.SampleSpacingZMetres * static_cast<float64>(lattice.Stride);
    switch (event->key())
    {
        case Qt::Key_Left:
            mCursor.XMetres -= stepX;
            break;
        case Qt::Key_Right:
            mCursor.XMetres += stepX;
            break;
        case Qt::Key_Up:
            mCursor.ZMetres -= stepZ;
            break;
        case Qt::Key_Down:
            mCursor.ZMetres += stepZ;
            break;
        case Qt::Key_Escape:
            if (mIsDrawing == false)
            {
                // Without a shape, Escape closes the dialog as usual.
                QWidget::keyPressEvent(event);
                return;
            }
            mIsDrawing = false;
            break;
        case Qt::Key_Return:
        case Qt::Key_Enter:
            if (mTool == HabitatMapTool::Inspect)
            {
                Q_EMIT Inspected(mCursor);
            }
            else if (mIsDrawing == true)
            {
                finishShape();
            }
            else
            {
                mStart = mCursor;
                mIsDrawing = true;
            }
            break;
        default:
            QWidget::keyPressEvent(event);
            return;
    }
    const procedural::HabitatPoint first = lattice.GetSamplePosition(lattice.Domain.Minimum);
    const procedural::HabitatPoint last = lattice.GetSamplePosition(lattice.Domain.Maximum);
    mCursor.XMetres = math::Clamp(mCursor.XMetres, first.XMetres, last.XMetres);
    mCursor.ZMetres = math::Clamp(mCursor.ZMetres, first.ZMetres, last.ZMetres);
    event->accept();
    update();
}
} // namespace ludus::editor
