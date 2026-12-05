#include "internal/panel_layout.h"

#include <algorithm>

#include <QWidget>

namespace ludus::editor
{
// NOLINTBEGIN(bugprone-easily-swappable-parameters): spacing in pixels, then the minimum and preferred column widths in
// characters.
SectionColumns::SectionColumns(QWidget* parentOrNull,
                               int spacingPixels,
                               int minimumColumnCharacters,
                               int preferredColumnCharacters)
    // NOLINTEND(bugprone-easily-swappable-parameters)
    : QLayout(parentOrNull), mMinimumColumnCharacters(minimumColumnCharacters),
      mPreferredColumnCharacters(preferredColumnCharacters)
{
    setContentsMargins(0, 0, 0, 0);
    setSpacing(spacingPixels);
}

SectionColumns::~SectionColumns()
{
    for (QLayoutItem* item : mItems)
    {
        delete item;
    }
}

void SectionColumns::addItem(QLayoutItem* item)
{
    mItems.append(item);
    invalidate();
}

int SectionColumns::count() const
{
    return static_cast<int>(mItems.size());
}

QLayoutItem* SectionColumns::itemAt(int index) const
{
    return mItems.value(index, nullptr);
}

QLayoutItem* SectionColumns::takeAt(int index)
{
    if (index < 0 || index >= mItems.size())
    {
        return nullptr;
    }
    QLayoutItem* item = mItems.takeAt(index);
    invalidate();
    return item;
}

Qt::Orientations SectionColumns::expandingDirections() const
{
    return Qt::Horizontal;
}

bool SectionColumns::hasHeightForWidth() const
{
    return true;
}

int SectionColumns::heightForWidth(int width) const
{
    return arrange(QRect(0, 0, width, 0), false);
}

void SectionColumns::setGeometry(const QRect& rectangle)
{
    QLayout::setGeometry(rectangle);
    static_cast<void>(arrange(rectangle, true));
}

QSize SectionColumns::sizeHint() const
{
    const QMargins margins = contentsMargins();
    const int columns = static_cast<int>(std::count_if(mItems.cbegin(), mItems.cend(), [](const QLayoutItem* item) {
        return item->isEmpty() == false;
    }));
    const int width = columns * columnWidthFor(mPreferredColumnCharacters) + std::max(columns - 1, 0) * spacing() +
                      margins.left() + margins.right();
    return {width, arrange(QRect(0, 0, width, 0), false)};
}

QSize SectionColumns::minimumSize() const
{
    int width = 0;
    int height = 0;
    for (const QLayoutItem* item : mItems)
    {
        if (item->isEmpty() == false)
        {
            width = std::max(width, item->minimumSize().width());
            height = std::max(height, item->minimumSize().height());
        }
    }
    const QMargins margins = contentsMargins();
    return {width + margins.left() + margins.right(), height + margins.top() + margins.bottom()};
}

bool SectionColumns::IsSideBySide(int width) const
{
    const QMargins margins = contentsMargins();
    const int shown = static_cast<int>(std::count_if(mItems.cbegin(), mItems.cend(), [](const QLayoutItem* item) {
        return item->isEmpty() == false;
    }));
    if (shown < 2)
    {
        return false;
    }
    const int available = width - margins.left() - margins.right();
    return (available - (shown - 1) * spacing()) / shown >= columnWidthFor(mMinimumColumnCharacters);
}

int SectionColumns::columnWidthFor(int characters) const
{
    const QWidget* parent = parentWidget();
    return characters * (parent != nullptr ? parent->fontMetrics().averageCharWidth() : 0);
}

int SectionColumns::sectionHeight(const QLayoutItem& item, int width) const
{
    const int wanted = item.hasHeightForWidth() == true ? item.heightForWidth(width) : item.sizeHint().height();
    return std::max(wanted, item.minimumSize().height());
}

int SectionColumns::arrange(const QRect& area, bool shouldPlace) const
{
    const QMargins margins = contentsMargins();
    const QRect inner = area.adjusted(margins.left(), margins.top(), -margins.right(), -margins.bottom());
    QList<QLayoutItem*> shown;
    for (QLayoutItem* item : mItems)
    {
        if (item->isEmpty() == false)
        {
            shown.append(item);
        }
    }
    if (shown.isEmpty() == true)
    {
        return margins.top() + margins.bottom();
    }
    const int width = std::max(inner.width(), 0);
    if (IsSideBySide(area.width()) == true)
    {
        const int count = static_cast<int>(shown.size());
        const int columnWidth = (width - (count - 1) * spacing()) / count;
        int height = 0;
        for (const QLayoutItem* item : std::as_const(shown))
        {
            height = std::max(height, sectionHeight(*item, columnWidth));
        }
        if (shouldPlace == true)
        {
            int x = inner.x();
            for (QLayoutItem* item : std::as_const(shown))
            {
                item->setGeometry(QRect(x, inner.y(), columnWidth, height));
                x += columnWidth + spacing();
            }
        }
        return height + margins.top() + margins.bottom();
    }
    int y = inner.y();
    for (QLayoutItem* item : std::as_const(shown))
    {
        const int height = sectionHeight(*item, width);
        if (shouldPlace == true)
        {
            item->setGeometry(QRect(inner.x(), y, width, height));
        }
        y += height + spacing();
    }
    return y - spacing() - area.y() + margins.bottom();
}
} // namespace ludus::editor
