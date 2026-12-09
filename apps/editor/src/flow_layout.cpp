#include "internal/flow_layout.h"

#include <algorithm>

#include <QWidget>

namespace ludus::editor
{
using foundation::int32;

FlowLayout::FlowLayout(QWidget* parentOrNull, int32 spacingPixels) : QLayout(parentOrNull)
{
    setContentsMargins(0, 0, 0, 0);
    setSpacing(spacingPixels);
}

FlowLayout::~FlowLayout()
{
    for (QLayoutItem* item : mItems)
    {
        delete item;
    }
}

void FlowLayout::SetKeepsNaturalWidths(bool shouldKeep)
{
    mShouldKeepNaturalWidths = shouldKeep;
    invalidate();
}

void FlowLayout::SetCentresItemsVertically(bool shouldCentre)
{
    mShouldCentreVertically = shouldCentre;
    invalidate();
}

void FlowLayout::SetFlexibleWidget(QWidget* widgetOrNull)
{
    mFlexibleWidgetOrNull = widgetOrNull;
    invalidate();
}

void FlowLayout::InsertWidget(int32 index, QWidget* widget)
{
    addChildWidget(widget);
    mItems.insert(std::clamp<qsizetype>(index, 0, mItems.size()), new QWidgetItem(widget));
    invalidate();
}

int32 FlowLayout::IndexOfWidget(const QWidget* widget) const
{
    for (qsizetype index = 0; index < mItems.size(); ++index)
    {
        if (mItems.at(index)->widget() == widget)
        {
            return static_cast<int32>(index);
        }
    }
    return -1;
}

void FlowLayout::addItem(QLayoutItem* item)
{
    mItems.append(item);
    invalidate();
}

int32 FlowLayout::centringOffset(int32 rowHeight, int32 itemHeight) const
{
    return mShouldCentreVertically == true ? std::max(rowHeight - itemHeight, 0) / 2 : 0;
}

int32 FlowLayout::basisWidth(const QLayoutItem& item) const
{
    // A flexible widget starts at its minimum so the others keep their full widths; it takes the spare room of its row.
    return mFlexibleWidgetOrNull != nullptr && item.widget() == mFlexibleWidgetOrNull ? item.minimumSize().width()
                                                                                      : item.sizeHint().width();
}

bool FlowLayout::isReservedWhileHidden(const QLayoutItem& item)
{
    // QWidgetItem reports such a widget as not empty and keeps its size hint while it is hidden.
    return item.widget() != nullptr && item.widget()->isHidden() == true && item.isEmpty() == false;
}

int FlowLayout::count() const
{
    return static_cast<int>(mItems.size());
}

QLayoutItem* FlowLayout::itemAt(int index) const
{
    return mItems.value(index, nullptr);
}

QLayoutItem* FlowLayout::takeAt(int index)
{
    if (index < 0 || index >= mItems.size())
    {
        return nullptr;
    }
    QLayoutItem* item = mItems.takeAt(index);
    invalidate();
    return item;
}

Qt::Orientations FlowLayout::expandingDirections() const
{
    return {};
}

bool FlowLayout::hasHeightForWidth() const
{
    return true;
}

int FlowLayout::heightForWidth(int width) const
{
    return arrange(QRect(0, 0, width, 0), false);
}

void FlowLayout::setGeometry(const QRect& rectangle)
{
    QLayout::setGeometry(rectangle);
    static_cast<void>(arrange(rectangle, true));
}

QSize FlowLayout::sizeHint() const
{
    int32 width = 0;
    int32 height = 0;
    int32 shown = 0;
    for (const QLayoutItem* item : mItems)
    {
        if (item->isEmpty() == true)
        {
            continue;
        }
        width += basisWidth(*item) + (shown > 0 ? spacing() : 0);
        height = std::max(height, item->sizeHint().height());
        ++shown;
    }
    const QMargins margins = contentsMargins();
    return {width + margins.left() + margins.right(), height + margins.top() + margins.bottom()};
}

QSize FlowLayout::minimumSize() const
{
    QSize size;
    for (const QLayoutItem* item : mItems)
    {
        if (item->isEmpty() == false)
        {
            size = size.expandedTo(item->minimumSize());
        }
    }
    const QMargins margins = contentsMargins();
    return size + QSize(margins.left() + margins.right(), margins.top() + margins.bottom());
}

int32 FlowLayout::arrange(const QRect& area, bool shouldPlace) const
{
    const QMargins margins = contentsMargins();
    const QRect inner = area.adjusted(margins.left(), margins.top(), -margins.right(), -margins.bottom());
    const int32 available = std::max(inner.width(), 0);
    QList<QLayoutItem*> shown;
    int32 rowWidth = 0;
    int32 cellWidth = 0;
    for (QLayoutItem* item : mItems)
    {
        // A hidden widget that keeps its size counts when measuring the height and is left out when placing, so the
        // others close up around it while the height stays the same.
        if (item->isEmpty() == true || (shouldPlace == true && isReservedWhileHidden(*item) == true))
        {
            continue;
        }
        const int32 width = basisWidth(*item);
        rowWidth += width + (shown.isEmpty() == false ? spacing() : 0);
        cellWidth = std::max(cellWidth, width);
        shown.append(item);
    }
    if (shown.isEmpty() == true)
    {
        return margins.top() + margins.bottom();
    }
    // Everything fits: one row at the items' own widths.
    if (rowWidth <= available)
    {
        const int32 spare = available - rowWidth;
        int32 rowHeight = 0;
        for (const QLayoutItem* item : std::as_const(shown))
        {
            rowHeight = std::max(rowHeight, item->sizeHint().height());
        }
        int32 x = inner.x();
        for (QLayoutItem* item : std::as_const(shown))
        {
            const QSize hint = item->sizeHint();
            const int32 width = basisWidth(*item) + (isFlexible(*item) == true ? spare : 0);
            if (shouldPlace == true)
            {
                item->setGeometry(QRect(QPoint(x, inner.y() + centringOffset(rowHeight, hint.height())),
                                        QSize(width, hint.height())));
            }
            x += width + spacing();
        }
        return inner.y() + rowHeight - area.y() + margins.bottom();
    }
    // Items that keep their own widths flow like words: a row ends where the next item no longer fits. A flexible
    // widget takes the room left at the end of its row.
    if (mShouldKeepNaturalWidths == true)
    {
        QList<int32> widths;
        for (const QLayoutItem* item : std::as_const(shown))
        {
            widths.append(std::min(basisWidth(*item), available));
        }
        int32 y = inner.y();
        qsizetype first = 0;
        while (first < shown.size())
        {
            qsizetype end = first;
            int32 usedWidth = 0;
            int32 rowHeight = 0;
            while (end < shown.size() && (end == first || usedWidth + spacing() + widths.at(end) <= available))
            {
                usedWidth += widths.at(end) + (end > first ? spacing() : 0);
                rowHeight = std::max(rowHeight, shown.at(end)->sizeHint().height());
                ++end;
            }
            int32 x = inner.x();
            for (qsizetype index = first; index < end; ++index)
            {
                const int32 width =
                    widths.at(index) + (isFlexible(*shown.at(index)) == true ? available - usedWidth : 0);
                if (shouldPlace == true)
                {
                    const int32 height = shown.at(index)->sizeHint().height();
                    shown.at(index)->setGeometry(QRect(x, y + centringOffset(rowHeight, height), width, height));
                }
                x += width + spacing();
            }
            y += rowHeight + spacing();
            first = end;
        }
        return y - spacing() - area.y() + margins.bottom();
    }
    // Otherwise a grid of equal cells as wide as the widest item, stretched to fill each row, so wrapped buttons
    // line up instead of leaving a ragged edge.
    cellWidth = std::min(cellWidth, available);
    const qsizetype columns =
        std::clamp<qsizetype>((available + spacing()) / std::max(cellWidth + spacing(), 1), 1, shown.size());
    const int32 columnCount = static_cast<int32>(columns);
    const int32 stretchedWidth = std::max(cellWidth, (available - (columnCount - 1) * spacing()) / columnCount);
    int32 y = inner.y();
    for (qsizetype first = 0; first < shown.size(); first += columns)
    {
        int32 rowHeight = 0;
        for (qsizetype index = first; index < std::min(first + columns, shown.size()); ++index)
        {
            rowHeight = std::max(rowHeight, shown.at(index)->sizeHint().height());
        }
        for (qsizetype index = first; index < std::min(first + columns, shown.size()); ++index)
        {
            const int32 column = static_cast<int32>(index - first);
            if (shouldPlace == true)
            {
                shown.at(index)->setGeometry(
                    QRect(inner.x() + column * (stretchedWidth + spacing()), y, stretchedWidth, rowHeight));
            }
        }
        y += rowHeight + spacing();
    }
    return y - spacing() - area.y() + margins.bottom();
}
} // namespace ludus::editor
