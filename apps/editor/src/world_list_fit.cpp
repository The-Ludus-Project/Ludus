#include "internal/world_list_fit.h"

#include "design_tokens.h"

#include <QHeaderView>
#include <QTreeWidget>
#include <QTreeWidgetItem>
#include <QWidget>

#include <algorithm>

namespace ludus::editor
{
namespace
{
/// Rows a squeezed list still shows.
constexpr foundation::int32 MINIMUM_ROWS = 2;
/// Rows a list shows by default even when it has fewer, so an empty or short list stays recognizably a list.
constexpr foundation::int32 PREFERRED_MINIMUM_ROWS = 3;
/// Rows beyond which a list stops asking for more height and takes whatever the column has to spare.
constexpr foundation::int32 PREFERRED_MAXIMUM_ROWS = 8;

foundation::int32 CountVisibleRows(const QTreeWidgetItem& item)
{
    foundation::int32 rows = 1;
    if (item.isExpanded() == true)
    {
        for (foundation::int32 index = 0; index < item.childCount(); ++index)
        {
            rows += CountVisibleRows(*item.child(index));
        }
    }
    return rows;
}
} // namespace

WorldListFit MeasureWorldListFit(const QTreeWidget& tree)
{
    foundation::int32 rows = 0;
    for (foundation::int32 index = 0; index < tree.topLevelItemCount(); ++index)
    {
        rows += CountVisibleRows(*tree.topLevelItem(index));
    }
    foundation::int32 rowHeight = tree.topLevelItemCount() > 0 ? tree.sizeHintForRow(0) : 0;
    if (rowHeight <= 0)
    {
        rowHeight = tree.fontMetrics().height() + design::SPACING_EXTRA_SMALL;
    }
    const foundation::int32 headerHeight = tree.isHeaderHidden() == true ? 0 : tree.header()->sizeHint().height();
    const foundation::int32 chrome = headerHeight + tree.frameWidth() * 2;
    WorldListFit fit;
    fit.MinimumHeight = chrome + MINIMUM_ROWS * rowHeight;
    fit.PreferredHeight = chrome + std::clamp(rows, PREFERRED_MINIMUM_ROWS, PREFERRED_MAXIMUM_ROWS) * rowHeight;
    fit.MaximumHeight = rows <= PREFERRED_MAXIMUM_ROWS ? fit.PreferredHeight : QWIDGETSIZE_MAX;
    return fit;
}

WorldListFit ApplyWorldListFit(QTreeWidget& inoutTree)
{
    const WorldListFit fit = MeasureWorldListFit(inoutTree);
    inoutTree.setMinimumHeight(fit.MinimumHeight);
    inoutTree.setMaximumHeight(fit.MaximumHeight);
    return fit;
}
} // namespace ludus::editor
