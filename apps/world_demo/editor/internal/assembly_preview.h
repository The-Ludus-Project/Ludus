#pragma once

class QDialog;
class QWidget;

namespace ludus::editor
{
/// Offline P3 rig, wardrobe and chassis assembly trial. The parent owns the dialog and its independent session.
[[nodiscard]] QDialog* CreateAssemblyPreview(QWidget& inoutParent);
[[nodiscard]] QWidget* CreateCollarPreview(QWidget& inoutParent);
} // namespace ludus::editor
