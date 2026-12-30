#pragma once

class QDialog;
class QWidget;

namespace ludus::editor
{
/// Offline two-tile region fixture. The parent owns the dialog and its independent planner.
[[nodiscard]] QDialog* CreateRegionPreview(QWidget& inoutParent);
} // namespace ludus::editor
