#pragma once

#include <QPalette>

class QString;
class QTableWidget;
class QWidget;

namespace ludus::editor
{
/// A read-only plan of equal cells with numbered columns. The parent owns it.
[[nodiscard]] QTableWidget* MakePlanGrid(QWidget& inoutParent, int rows, int columns);
/// Label and color one cell. The label is also its tooltip.
void PutPlanCell(QTableWidget& inoutGrid, int row, int column, const QString& label, QPalette::ColorRole role);
} // namespace ludus::editor
