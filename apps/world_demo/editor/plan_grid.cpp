#include "internal/plan_grid.h"

#include <QHeaderView>
#include <QString>
#include <QTableWidget>

namespace ludus::editor
{
namespace
{
constexpr int CELL_PADDING = 12;
} // namespace

QTableWidget* MakePlanGrid(QWidget& inoutParent, int rows, int columns)
{
    QTableWidget* grid = new QTableWidget(rows, columns, &inoutParent);
    grid->setEditTriggers(QAbstractItemView::NoEditTriggers);
    grid->setSelectionMode(QAbstractItemView::NoSelection);
    grid->verticalHeader()->hide();
    for (int x = 0; x < columns; ++x)
    {
        grid->setHorizontalHeaderItem(x, new QTableWidgetItem(QString::number(x)));
    }
    grid->horizontalHeader()->setMinimumSectionSize(grid->fontMetrics().horizontalAdvance(QStringLiteral("00")) +
                                                    CELL_PADDING);
    grid->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
    grid->verticalHeader()->setSectionResizeMode(QHeaderView::Stretch);
    return grid;
}

void PutPlanCell(QTableWidget& inoutGrid, int row, int column, const QString& label, QPalette::ColorRole role)
{
    QTableWidgetItem* item = new QTableWidgetItem(label);
    item->setToolTip(label);
    item->setTextAlignment(Qt::AlignCenter);
    item->setBackground(inoutGrid.palette().brush(role));
    item->setForeground(
        inoutGrid.palette().brush(role == QPalette::Highlight ? QPalette::HighlightedText : QPalette::Text));
    inoutGrid.setItem(row, column, item);
}
} // namespace ludus::editor
