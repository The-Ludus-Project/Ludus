#pragma once

class QWidget;
class QDialog;
class QString;

namespace ludus::editor
{
// Open a separate settings source and preview. Player preferences are never read by the tool.
QDialog* OpenUiSourceOrNull(QWidget& inoutOwner, const QString& path);
void OpenUiWorkflow(QWidget& inoutOwner, const QString& directory);
} // namespace ludus::editor
