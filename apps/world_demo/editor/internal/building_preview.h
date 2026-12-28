#pragma once

class QDialog;
class QWidget;

namespace ludus::editor
{
/// Offline courtyard fixture. The parent owns the dialog and its independent staging session.
[[nodiscard]] QDialog* CreateBuildingPreview(QWidget& inoutParent);
} // namespace ludus::editor
