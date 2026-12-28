#include "internal/sequence_timeline_view.h"
#include "design_tokens.h"

#include <ludus/foundation/math/scalar.hpp>

#include <QAction>
#include <QHeaderView>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPainter>
#include <QScrollBar>
#include <QSignalBlocker>
#include <QSplitter>
#include <QTreeWidget>
#include <QTreeWidgetItemIterator>
#include <QVBoxLayout>
#include <QWheelEvent>

#include <limits>

namespace ludus::editor
{
using namespace foundation;
namespace sequence = content::sequence_content;
namespace sequencer = gameplay::sequencer;
namespace
{
enum Column : uint8
{
    NameColumn,
    TimeColumn,
    ValueColumn,
    BlendColumn,
    ColumnCount,
};
constexpr int KIND_ROLE = Qt::UserRole;
constexpr int ID_ROLE = Qt::UserRole + 1;
constexpr int TICK_ROLE = Qt::UserRole + 2;
constexpr int KEY_RADIUS_PIXELS = 5;
constexpr int KEY_REACH_PIXELS = 7;
constexpr int CANVAS_MARGIN_PIXELS = design::SPACING_MEDIUM;
/// Smallest width of the outline and of the canvas, which keeps the canvas's margins and some room between them.
constexpr int MINIMUM_WIDTH_PIXELS = 48;
constexpr int RULER_LABEL_PIXELS = 84;
constexpr int VIEW_HEIGHT_PIXELS = 190;
constexpr int OUTLINE_WIDTH_PIXELS = 520;
constexpr int NAME_WIDTH_PIXELS = 220;
constexpr int TIME_WIDTH_PIXELS = 80;
constexpr int VALUE_WIDTH_PIXELS = 130;
constexpr int BLEND_WIDTH_PIXELS = 60;
constexpr int CANVAS_WIDTH_PIXELS = 360;
constexpr float64 WHEEL_ZOOM_STEP = 1.25;
constexpr float64 WHEEL_NOTCH = 120;
constexpr float64 WHEEL_PAN_PIXELS = 60;
/// Thinnest visible span in ticks, which still separates neighbouring ticks on screen.
constexpr float64 MINIMUM_VIEW_TICKS = 16;
constexpr float64 DECADE = 10;

/// Mix `front` over `back`, so lines follow the theme's own text and base colours.
QColor Blend(const QColor& front, const QColor& back, float64 weight)
{
    const auto mix = [weight](int over, int under) {
        return static_cast<int>(math::Floor(over * weight + under * (1 - weight) + 0.5));
    };
    return {mix(front.red(), back.red()), mix(front.green(), back.green()), mix(front.blue(), back.blue())};
}

SequenceItem GetItem(const QTreeWidgetItem& row)
{
    return
    {
        .Kind = static_cast<SequenceItemKind>(row.data(NameColumn, KIND_ROLE).toInt()),
        .Id = row.data(NameColumn, ID_ROLE).toULongLong(),
        .Tick = row.data(NameColumn, TICK_ROLE).toULongLong(),
    };
}

void SetItem(QTreeWidgetItem& inoutRow, const SequenceItem& item)
{
    inoutRow.setData(NameColumn, KIND_ROLE, static_cast<int>(item.Kind));
    inoutRow.setData(NameColumn, ID_ROLE, QVariant::fromValue<qulonglong>(item.Id));
    inoutRow.setData(NameColumn, TICK_ROLE, QVariant::fromValue<qulonglong>(item.Tick));
}

QPolygonF MakeDiamond(QPointF centre, float64 radius)
{
    return QPolygonF{{centre + QPointF(0, -radius),
                      centre + QPointF(radius, 0),
                      centre + QPointF(0, radius),
                      centre + QPointF(-radius, 0)}};
}
} // namespace

class SequenceTimelineView::Canvas final : public QWidget
{
public:
    explicit Canvas(SequenceTimelineView& inoutView) : QWidget(&inoutView), mView(inoutView)
    {
        setObjectName(QStringLiteral("worldSequenceCanvas"));
        setFocusPolicy(Qt::StrongFocus);
        setMouseTracking(true);
        setMinimumWidth(MINIMUM_WIDTH_PIXELS);
    }
    [[nodiscard]] QSize sizeHint() const override
    {
        return {CANVAS_WIDTH_PIXELS, VIEW_HEIGHT_PIXELS};
    }

protected:
    void paintEvent(QPaintEvent* /*event*/) override
    {
        QPainter painter(this);
        mView.paintCanvas(painter);
    }
    void mousePressEvent(QMouseEvent* event) override
    {
        mView.pressCanvas(*event);
    }
    void mouseMoveEvent(QMouseEvent* event) override
    {
        mView.moveCanvas(*event);
    }
    void mouseReleaseEvent(QMouseEvent* event) override
    {
        if (event->button() == Qt::LeftButton)
        {
            mView.releaseCanvas();
        }
    }
    void mouseDoubleClickEvent(QMouseEvent* event) override
    {
        if (mView.findMark(event->pos()) != nullptr)
        {
            Q_EMIT mView.EditRequested();
        }
    }
    void wheelEvent(QWheelEvent* event) override
    {
        const float64 notches = event->angleDelta().y() / WHEEL_NOTCH;
        if (event->modifiers().testFlag(Qt::ControlModifier) == true)
        {
            mView.zoomCanvas(math::Pow(WHEEL_ZOOM_STEP, notches), event->position().x());
        }
        else if (event->modifiers().testFlag(Qt::ShiftModifier) == true || event->angleDelta().x() != 0)
        {
            const float64 sideways = event->angleDelta().x() != 0 ? event->angleDelta().x() / WHEEL_NOTCH : notches;
            mView.panCanvas(-sideways * WHEEL_PAN_PIXELS);
        }
        else
        {
            QScrollBar* scroll = mView.mOutline->verticalScrollBar();
            scroll->setValue(scroll->value() - static_cast<int>(notches * scroll->singleStep()));
        }
        event->accept();
    }

private:
    SequenceTimelineView& mView;
};

SequenceTimelineView::SequenceTimelineView(QWidget* parentOrNull)
    : QWidget(parentOrNull), mOutline(new QTreeWidget(this)), mCanvas(new Canvas(*this))
{
    setObjectName(QStringLiteral("worldSequenceView"));
    QVBoxLayout* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    QSplitter* splitter = new QSplitter(Qt::Horizontal, this);
    splitter->addWidget(mOutline);
    splitter->addWidget(mCanvas);
    splitter->setStretchFactor(1, 1);
    splitter->setSizes({OUTLINE_WIDTH_PIXELS, CANVAS_WIDTH_PIXELS});
    layout->addWidget(splitter);
    setFixedHeight(VIEW_HEIGHT_PIXELS);

    mOutline->setObjectName(QStringLiteral("worldSequenceOutline"));
    mOutline->setAccessibleName(tr("Sequence tracks and keys"));
    mOutline->setColumnCount(ColumnCount);
    mOutline->setHeaderLabels({tr("Track"), tr("Time"), tr("Value"), tr("Blend")});
    mOutline->setColumnWidth(NameColumn, NAME_WIDTH_PIXELS);
    mOutline->setColumnWidth(TimeColumn, TIME_WIDTH_PIXELS);
    mOutline->setColumnWidth(ValueColumn, VALUE_WIDTH_PIXELS);
    mOutline->setColumnWidth(BlendColumn, BLEND_WIDTH_PIXELS);
    mOutline->setUniformRowHeights(true);
    mOutline->setSelectionMode(QAbstractItemView::SingleSelection);
    mOutline->setEditTriggers(QAbstractItemView::NoEditTriggers);
    mOutline->setExpandsOnDoubleClick(false);
    mOutline->setContextMenuPolicy(Qt::CustomContextMenu);
    mOutline->setMinimumWidth(MINIMUM_WIDTH_PIXELS);
    mCanvas->setAccessibleName(tr("Sequence keys on a time ruler"));
    mCanvas->setContextMenuPolicy(Qt::CustomContextMenu);
    mOutline->installEventFilter(this);
    mCanvas->installEventFilter(this);

    connect(mOutline, &QTreeWidget::currentItemChanged, this, [this](QTreeWidgetItem* rowOrNull) {
        if (mIsRefreshing == false && rowOrNull != nullptr)
        {
            mSelection = GetItem(*rowOrNull);
            mCanvas->update();
            Q_EMIT SelectionChanged();
        }
    });
    connect(mOutline, &QTreeWidget::itemChanged, this, [this](QTreeWidgetItem* row, int column) {
        const SequenceItem item = GetItem(*row);
        if (mIsRefreshing == false && column == NameColumn && item.Kind == SequenceItemKind::Track)
        {
            const bool isEnabled = row->checkState(NameColumn) == Qt::Checked;
            // The owner may reject the change, so show the document's state until it accepts.
            const QSignalBlocker blocker(mOutline);
            row->setCheckState(NameColumn, isEnabled == true ? Qt::Unchecked : Qt::Checked);
            // Rebuilding rows inside itemChanged would delete the row Qt is still handling.
            QMetaObject::invokeMethod(
                this,
                [this, item, isEnabled]() { Q_EMIT TrackEnabledRequested(item.Id, isEnabled); },
                Qt::QueuedConnection);
        }
    });
    connect(mOutline, &QTreeWidget::itemDoubleClicked, this, [this]() { Q_EMIT EditRequested(); });
    connect(mOutline->verticalScrollBar(), &QScrollBar::valueChanged, mCanvas, [this]() { mCanvas->update(); });
    connect(mOutline, &QTreeWidget::itemExpanded, mCanvas, [this]() { mCanvas->update(); });
    connect(mOutline, &QTreeWidget::itemCollapsed, mCanvas, [this]() { mCanvas->update(); });
    connect(mOutline, &QWidget::customContextMenuRequested, this, [this](const QPoint& position) {
        Q_EMIT ContextMenuRequested(mOutline->viewport()->mapToGlobal(position));
    });
    connect(mCanvas, &QWidget::customContextMenuRequested, this, [this](const QPoint& position) {
        if (const Mark* markOrNull = findMark(position); markOrNull != nullptr)
        {
            SetSelection(markOrNull->Item);
            Q_EMIT SelectionChanged();
        }
        Q_EMIT ContextMenuRequested(mCanvas->mapToGlobal(position));
    });
}

void SequenceTimelineView::SetDocument(const sequence::SequenceDocument& document,
                                       const QHash<uint64, QString>& bindingNames,
                                       const QSet<uint64>& missingBindings)
{
    CancelDrag();
    mIsRefreshing = true;
    QSet<uint64> collapsed;
    QSet<uint64> expandedTracks;
    for (QTreeWidgetItemIterator row(mOutline); *row != nullptr; ++row)
    {
        const SequenceItem item = GetItem(**row);
        if (item.Kind == SequenceItemKind::Binding && (*row)->isExpanded() == false)
        {
            collapsed.insert(item.Id);
        }
        if (item.Kind == SequenceItemKind::Track && (*row)->isExpanded() == true)
        {
            expandedTracks.insert(item.Id);
        }
    }
    const bool hasNewRange = mHasDocument == false || mStartTick != document.PlaybackStartTick ||
                             mEndTick != document.PlaybackEndTick || mTicksPerSecond != document.TicksPerSecond;
    mHasDocument = true;
    mTicksPerSecond = document.TicksPerSecond;
    mStartTick = document.PlaybackStartTick;
    mEndTick = document.PlaybackEndTick;
    mOutline->clear();
    mMarks.clear();
    if (document.CameraSelection.IsEmpty() == false)
    {
        QTreeWidgetItem* cuts = new QTreeWidgetItem(mOutline, {tr("Camera Cuts")});
        SetItem(*cuts, {});
        for (const sequencer::SequenceCameraInterval& interval : document.CameraSelection)
        {
            QTreeWidgetItem* row = new QTreeWidgetItem(cuts, {bindingNames.value(interval.CameraBindingId)});
            const SequenceItem item{ .Kind = SequenceItemKind::CameraCut, .Tick = interval.StartTick };
            SetItem(*row, item);
            row->setText(ValueColumn, tr("cut"));
            mMarks.append({ .Item = item, .Row = cuts, .IsStep = true });
        }
    }
    for (const sequence::SequenceBindingRecord& binding : document.Bindings)
    {
        const bool isMissing = missingBindings.contains(binding.BindingId);
        QTreeWidgetItem* bindingRow = new QTreeWidgetItem(mOutline, {bindingNames.value(binding.BindingId)});
        SetItem(*bindingRow, { .Kind = SequenceItemKind::Binding, .Id = binding.BindingId });
        bindingRow->setText(ValueColumn, isMissing == true ? tr("missing target") : QString());
        for (usize trackIndex = 0; trackIndex < document.Tracks.GetSize(); ++trackIndex)
        {
            const sequence::SequenceTrackRecord& track = document.Tracks[trackIndex];
            if (track.BindingId != binding.BindingId)
            {
                continue;
            }
            QTreeWidgetItem* trackRow = new QTreeWidgetItem(bindingRow, {GetSequenceTrackName(track)});
            SetItem(*trackRow, { .Kind = SequenceItemKind::Track, .Id = track.TrackId });
            trackRow->setFlags(trackRow->flags() | Qt::ItemIsUserCheckable);
            trackRow->setCheckState(NameColumn, track.IsEnabled == true ? Qt::Checked : Qt::Unchecked);
            trackRow->setText(TimeColumn, track.KeyCount == 1 ? tr("1 key") : tr("%1 keys").arg(track.KeyCount));
            trackRow->setText(ValueColumn, track.IsEnabled == true ? QString() : tr("muted"));
            for (usize keyIndex = 0; keyIndex < track.KeyCount; ++keyIndex)
            {
                sequence::SequenceKey key;
                if (sequence::TryGetSequenceKey(document, trackIndex, keyIndex, key) == false)
                {
                    continue;
                }
                const SequenceItem item{ .Kind = SequenceItemKind::Key, .Id = track.TrackId, .Tick = key.Tick };
                const bool isStep = key.Channel == sequencer::SequenceChannel::Visibility ||
                                    key.Interpolation == sequencer::SequenceInterpolation::Step;
                QTreeWidgetItem* keyRow = new QTreeWidgetItem(trackRow, {tr("Key %1").arg(keyIndex + 1)});
                SetItem(*keyRow, item);
                keyRow->setText(ValueColumn, FormatSequenceValue(key));
                keyRow->setText(BlendColumn, isStep == true ? tr("Step") : tr("Linear"));
                mMarks.append({ .Item = item, .Row = trackRow, .IsStep = isStep });
            }
            trackRow->setExpanded(expandedTracks.contains(track.TrackId));
        }
        bindingRow->setExpanded(collapsed.contains(binding.BindingId) == false);
    }
    refreshTexts();
    selectRow(findRow(mSelection));
    mIsRefreshing = false;
    if (hasNewRange == true)
    {
        ZoomToRange();
    }
    mCanvas->update();
}

void SequenceTimelineView::Clear()
{
    CancelDrag();
    mIsRefreshing = true;
    mOutline->clear();
    mIsRefreshing = false;
    mMarks.clear();
    mSelection = {};
    mHasDocument = false;
    mHasPresented = false;
    mCanvas->update();
}

void SequenceTimelineView::SetUnit(const SequenceTimeUnit& unit)
{
    mUnit = unit;
    refreshTexts();
    mCanvas->update();
}

void SequenceTimelineView::refreshTexts()
{
    const bool wasRefreshing = mIsRefreshing;
    mIsRefreshing = true;
    for (QTreeWidgetItemIterator row(mOutline); *row != nullptr; ++row)
    {
        const SequenceItem item = GetItem(**row);
        if (item.Kind == SequenceItemKind::Key || item.Kind == SequenceItemKind::CameraCut)
        {
            (*row)->setText(TimeColumn, FormatSequenceTime(item.Tick, mTicksPerSecond, mUnit));
        }
    }
    mIsRefreshing = wasRefreshing;
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
void SequenceTimelineView::SetPlayhead(uint64 requestedTick, uint64 presentedTick, bool hasPresented)
{
    mRequestedTick = requestedTick;
    mPresentedTick = presentedTick;
    mHasPresented = hasPresented;
    mCanvas->update();
}

void SequenceTimelineView::SetSelection(const SequenceItem& item)
{
    mSelection = item;
    mIsRefreshing = true;
    selectRow(findRow(item));
    mIsRefreshing = false;
    mCanvas->update();
}

const SequenceItem& SequenceTimelineView::GetSelection() const noexcept
{
    return mSelection;
}

void SequenceTimelineView::SetKeyboardActions(const QList<QAction*>& actions)
{
    mActions = actions;
}

QTreeWidgetItem* SequenceTimelineView::findRow(const SequenceItem& item) const
{
    if (item.Kind == SequenceItemKind::None)
    {
        return nullptr;
    }
    for (QTreeWidgetItemIterator row(mOutline); *row != nullptr; ++row)
    {
        if (GetItem(**row) == item)
        {
            return *row;
        }
    }
    return nullptr;
}

void SequenceTimelineView::selectRow(QTreeWidgetItem* rowOrNull)
{
    // A key inside a collapsed track stays selected without opening the track.
    mOutline->setCurrentItem(rowOrNull);
    if (rowOrNull == nullptr)
    {
        mOutline->clearSelection();
    }
}

QTreeWidgetItem* SequenceTimelineView::getShownRow(QTreeWidgetItem* rowOrNull) const
{
    QTreeWidgetItem* shownOrNull = rowOrNull;
    for (QTreeWidgetItem* parentOrNull = rowOrNull != nullptr ? rowOrNull->parent() : nullptr; parentOrNull != nullptr;
         parentOrNull = parentOrNull->parent())
    {
        if (parentOrNull->isExpanded() == false)
        {
            shownOrNull = parentOrNull;
        }
    }
    return shownOrNull;
}

int SequenceTimelineView::getRowCentre(QTreeWidgetItem* row) const
{
    const QPoint centre = mOutline->visualItemRect(getShownRow(row)).center();
    return mCanvas->mapFromGlobal(mOutline->viewport()->mapToGlobal(centre)).y();
}

float64 SequenceTimelineView::getPosition(float64 tick) const
{
    const float64 width = math::Max(1, mCanvas->width() - 2 * CANVAS_MARGIN_PIXELS);
    return CANVAS_MARGIN_PIXELS + (tick - mViewStart) / (mViewEnd - mViewStart) * width;
}

uint64 SequenceTimelineView::getTick(float64 position) const
{
    const float64 width = math::Max(1, mCanvas->width() - 2 * CANVAS_MARGIN_PIXELS);
    const float64 tick = mViewStart + (position - CANVAS_MARGIN_PIXELS) / width * (mViewEnd - mViewStart);
    return tick <= 0 ? 0 : static_cast<uint64>(tick);
}

bool SequenceTimelineView::TryGetKeyPosition(uint64 trackId, uint64 tick, QPoint& outPosition) const
{
    for (const Mark& mark : mMarks)
    {
        const float64 x = getPosition(static_cast<float64>(tick));
        const int y = getRowCentre(mark.Row);
        if (mark.Item.Kind == SequenceItemKind::Key && mark.Item.Id == trackId && mark.Item.Tick == tick && x >= 0 &&
            x < mCanvas->width() && y > mOutline->header()->height() && y < mCanvas->height())
        {
            outPosition = {static_cast<int>(math::Floor(x)), y};
            return true;
        }
    }
    return false;
}

const SequenceTimelineView::Mark* SequenceTimelineView::findMark(QPoint position) const
{
    const Mark* nearestOrNull = nullptr;
    float64 nearest = KEY_REACH_PIXELS;
    for (const Mark& mark : mMarks)
    {
        const float64 distance = math::Abs(getPosition(static_cast<float64>(mark.Item.Tick)) - position.x());
        if (qAbs(getRowCentre(mark.Row) - position.y()) > KEY_REACH_PIXELS || distance > nearest)
        {
            continue;
        }
        // Overlapping keys keep the current one, so a click never swaps the selection silently.
        if (distance < nearest || nearestOrNull == nullptr || mark.Item == mSelection)
        {
            nearest = distance;
            nearestOrNull = &mark;
        }
    }
    return nearestOrNull;
}

void SequenceTimelineView::paintRuler(QPainter& inoutPainter)
{
    const int height = mOutline->header()->height();
    const float64 pixelsPerTick = (getPosition(mViewEnd) - getPosition(mViewStart)) / (mViewEnd - mViewStart);
    const bool hasFrames = mUnit.Kind == SequenceTimeUnitKind::Frames;
    const float64 ticksPerUnit =
        hasFrames == true ? static_cast<float64>(mTicksPerSecond) * mUnit.Rate.Denominator / mUnit.Rate.Numerator
                          : static_cast<float64>(mTicksPerSecond);
    // Choose the finest 1, 2 or 5 step whose labels do not touch.
    float64 step = hasFrames == true ? 1 : math::Pow(DECADE, -SEQUENCE_TIME_DECIMALS);
    constexpr float64 GROWTH[]{2, 2.5, 2}; // ludus-style: magic-number 1, 2, 5, 10 progression
    for (usize index = 0; step * ticksPerUnit * pixelsPerTick < RULER_LABEL_PIXELS; ++index)
    {
        step *= GROWTH[index % std::size(GROWTH)];
    }
    inoutPainter.setPen(palette().color(QPalette::Text));
    const float64 ticksPerDivision = step * ticksPerUnit;
    const uint64 first = static_cast<uint64>(math::Max(0.0, math::Floor(mViewStart / ticksPerDivision)));
    for (uint64 division = first; static_cast<float64>(division) * ticksPerDivision <= mViewEnd; ++division)
    {
        // Decimal steps such as 0.2 are not binary fractions, so a product this near a tick names that tick.
        constexpr float64 TICK_TOLERANCE = 1e-3;
        const float64 position = static_cast<float64>(division) * ticksPerDivision;
        const float64 nearest = math::Floor(position + 0.5);
        const uint64 tick =
            static_cast<uint64>(math::Abs(position - nearest) < TICK_TOLERANCE ? nearest : math::Ceil(position));
        const float64 x = getPosition(static_cast<float64>(tick));
        // The last label stands before its line when there is no room after it.
        const bool isClipped = x + RULER_LABEL_PIXELS * 0.5 > mCanvas->width();
        const Qt::Alignment alignment = Qt::AlignVCenter | (isClipped == true ? Qt::AlignRight : Qt::AlignLeft);
        inoutPainter.drawLine(QPointF(x, height - KEY_RADIUS_PIXELS), QPointF(x, height));
        inoutPainter.drawText(
            QRectF(isClipped == true ? x - RULER_LABEL_PIXELS - 2 : x + 2, 0, RULER_LABEL_PIXELS, height),
            static_cast<int>(alignment.toInt()),
            FormatSequenceTime(tick, mTicksPerSecond, mUnit));
    }
}

void SequenceTimelineView::paintCanvas(QPainter& inoutPainter)
{
    const QColor base = palette().color(QPalette::Base);
    const QColor text = palette().color(QPalette::Text);
    const QColor highlight = palette().color(QPalette::Highlight);
    const int header = mOutline->header()->height();
    inoutPainter.fillRect(mCanvas->rect(), base);
    if (mHasDocument == false)
    {
        return;
    }
    constexpr float64 RANGE_WEIGHT = 0.08;
    constexpr float64 LINE_WEIGHT = 0.3;
    constexpr float64 MUTED_WEIGHT = 0.45;
    const float64 start = getPosition(static_cast<float64>(mStartTick));
    const float64 end = getPosition(static_cast<float64>(mEndTick));
    inoutPainter.fillRect(QRectF(start, 0, end - start, mCanvas->height()), Blend(text, base, RANGE_WEIGHT));
    paintRuler(inoutPainter);
    inoutPainter.setPen(Blend(text, base, LINE_WEIGHT));
    inoutPainter.drawLine(0, header, mCanvas->width(), header);

    inoutPainter.save();
    inoutPainter.setClipRect(QRect(0, header + 1, mCanvas->width(), mCanvas->height()));
    inoutPainter.setRenderHint(QPainter::Antialiasing);
    const auto paintMark = [&](const Mark& mark, uint64 tick, bool isSelected) {
        const QPointF centre(getPosition(static_cast<float64>(tick)), getRowCentre(mark.Row));
        const bool isMuted =
            mark.Item.Kind == SequenceItemKind::Key && mark.Row->checkState(NameColumn) == Qt::Unchecked;
        const QColor colour = isSelected == true ? highlight : Blend(text, base, isMuted == true ? MUTED_WEIGHT : 1);
        inoutPainter.setPen(QPen(isSelected == true ? text : colour, isSelected == true ? 2 : 1));
        inoutPainter.setBrush(isMuted == true && isSelected == false ? QBrush(base) : QBrush(colour));
        if (mark.IsStep == true)
        {
            inoutPainter.drawRect(QRectF(centre.x() - KEY_RADIUS_PIXELS + 1,
                                         centre.y() - KEY_RADIUS_PIXELS + 1,
                                         2 * (KEY_RADIUS_PIXELS - 1),
                                         2 * (KEY_RADIUS_PIXELS - 1)));
        }
        else
        {
            inoutPainter.drawPolygon(MakeDiamond(centre, KEY_RADIUS_PIXELS));
        }
        // A selected key outside the zoomed range leaves a pointer at the edge of its row.
        if (isSelected == true && (centre.x() < 0 || centre.x() > mCanvas->width()))
        {
            const bool isLeft = centre.x() < 0;
            const float64 tip = isLeft == true ? 2 : mCanvas->width() - 2;
            const float64 tail = tip + (isLeft == true ? 1 : -1) * 2 * KEY_RADIUS_PIXELS;
            inoutPainter.drawPolygon(QPolygonF{{QPointF(tip, centre.y()),
                                                QPointF(tail, centre.y() - KEY_RADIUS_PIXELS),
                                                QPointF(tail, centre.y() + KEY_RADIUS_PIXELS)}});
        }
    };
    const Mark* selectedOrNull = nullptr;
    for (const Mark& mark : mMarks)
    {
        if (mark.Item == mSelection)
        {
            selectedOrNull = &mark;
        }
        else
        {
            paintMark(mark, mark.Item.Tick, false);
        }
    }
    if (selectedOrNull != nullptr)
    {
        paintMark(*selectedOrNull, mDrag.HasMoved == true ? mDrag.Tick : selectedOrNull->Item.Tick, true);
    }
    inoutPainter.restore();

    if (mHasPresented == true && mPresentedTick != mRequestedTick)
    {
        const float64 x = getPosition(static_cast<float64>(mPresentedTick));
        inoutPainter.setPen(QPen(text, 1, Qt::DashLine));
        inoutPainter.drawLine(QPointF(x, 0), QPointF(x, mCanvas->height()));
    }
    const float64 x = getPosition(static_cast<float64>(mRequestedTick));
    inoutPainter.setPen(QPen(highlight, 2));
    inoutPainter.drawLine(QPointF(x, 0), QPointF(x, mCanvas->height()));
}

void SequenceTimelineView::pressCanvas(const QMouseEvent& event)
{
    if (mHasDocument == false || event.button() != Qt::LeftButton)
    {
        return;
    }
    mCanvas->setFocus(Qt::MouseFocusReason);
    const Mark* markOrNull = findMark(event.pos());
    if (markOrNull != nullptr && event.pos().y() > mOutline->header()->height())
    {
        // Selecting may restart the preview, which rebuilds the marks and cancels any drag, so the drag starts after.
        const SequenceItem item = markOrNull->Item;
        SetSelection(item);
        Q_EMIT SelectionChanged();
        mDrag =
        {
            .Item = item,
            .PressPosition = event.pos(),
            .Tick = item.Tick,
            .IsActive = true,
        };
        return;
    }
    Q_EMIT SeekRequested(SnapSequenceFrame(getTick(event.position().x()), mTicksPerSecond, mUnit));
}

void SequenceTimelineView::moveCanvas(const QMouseEvent& event)
{
    if (event.buttons().testFlag(Qt::LeftButton) == false || mHasDocument == false)
    {
        return;
    }
    const uint64 pointed = getTick(event.position().x());
    // Alt keeps the pointed time; otherwise keys and the playhead land on whole frames.
    const uint64 tick = event.modifiers().testFlag(Qt::AltModifier) == true
                            ? pointed
                            : SnapSequenceFrame(pointed, mTicksPerSecond, mUnit);
    if (mDrag.IsActive == false)
    {
        Q_EMIT SeekRequested(tick);
        return;
    }
    if (mDrag.HasMoved == true || qAbs(event.pos().x() - mDrag.PressPosition.x()) > 2)
    {
        mDrag.HasMoved = true;
        mDrag.Tick = tick;
        mCanvas->setToolTip(FormatSequenceTime(tick, mTicksPerSecond, mUnit));
        mCanvas->update();
    }
}

void SequenceTimelineView::releaseCanvas()
{
    const Drag drag = mDrag;
    CancelDrag();
    if (drag.HasMoved == true && drag.Tick != drag.Item.Tick)
    {
        Q_EMIT MoveRequested(drag.Item, drag.Tick);
    }
}

bool SequenceTimelineView::IsDraggingKey() const noexcept
{
    return mDrag.HasMoved;
}

bool SequenceTimelineView::CancelDrag()
{
    const bool wasActive = mDrag.IsActive;
    mDrag = {};
    mCanvas->setToolTip({});
    mCanvas->update();
    return wasActive;
}

void SequenceTimelineView::ZoomBy(float64 factor)
{
    zoomCanvas(factor, getPosition(static_cast<float64>(mRequestedTick)));
}

void SequenceTimelineView::ZoomToRange()
{
    mViewStart = static_cast<float64>(mStartTick);
    mViewEnd = math::Max(mViewStart + MINIMUM_VIEW_TICKS, static_cast<float64>(mEndTick));
    mCanvas->update();
}

void SequenceTimelineView::zoomCanvas(float64 factor, float64 position) // NOLINT(bugprone-easily-swappable-parameters)
{
    const float64 width = math::Max(1, mCanvas->width() - 2 * CANVAS_MARGIN_PIXELS);
    const float64 fraction = math::Clamp((position - CANVAS_MARGIN_PIXELS) / width, 0.0, 1.0);
    const float64 span = mViewEnd - mViewStart;
    const float64 anchor = mViewStart + fraction * span;
    const float64 next =
        math::Clamp(span / factor, MINIMUM_VIEW_TICKS, static_cast<float64>(sequencer::MAX_SEQUENCE_SPAN_TICKS));
    mViewStart = math::Max(0.0, anchor - fraction * next);
    mViewEnd = mViewStart + next;
    mCanvas->update();
}

void SequenceTimelineView::panCanvas(float64 pixels)
{
    const float64 width = math::Max(1, mCanvas->width() - 2 * CANVAS_MARGIN_PIXELS);
    const float64 span = mViewEnd - mViewStart;
    mViewStart = math::Max(0.0, mViewStart + pixels / width * span);
    mViewEnd = mViewStart + span;
    mCanvas->update();
}

bool SequenceTimelineView::eventFilter(QObject* watched, QEvent* event)
{
    if (event->type() == QEvent::FocusOut || event->type() == QEvent::UngrabMouse)
    {
        // Losing the pointer mid-drag must not commit a time the author did not choose.
        static_cast<void>(watched == mCanvas && mDrag.HasMoved == true && CancelDrag());
        return false;
    }
    if (event->type() != QEvent::ShortcutOverride && event->type() != QEvent::KeyPress)
    {
        return QWidget::eventFilter(watched, event);
    }
    QKeyEvent* key = static_cast<QKeyEvent*>(event);
    const bool isEscape = key->key() == Qt::Key_Escape && mDrag.IsActive == true;
    const bool isEdit = key->key() == Qt::Key_Return || key->key() == Qt::Key_Enter;
    QAction* actionOrNull = nullptr;
    for (QAction* action : mActions)
    {
        if (action->shortcut().isEmpty() == false && action->shortcut() == QKeySequence(key->keyCombination()))
        {
            actionOrNull = action;
        }
    }
    if (isEscape == false && isEdit == false && actionOrNull == nullptr)
    {
        return QWidget::eventFilter(watched, event);
    }
    event->accept();
    if (event->type() == QEvent::ShortcutOverride)
    {
        return true;
    }
    if (isEscape == true)
    {
        CancelDrag();
    }
    else if (isEdit == true)
    {
        Q_EMIT EditRequested();
    }
    else
    {
        actionOrNull->trigger();
    }
    return true;
}
} // namespace ludus::editor
