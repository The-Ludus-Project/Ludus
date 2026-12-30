#pragma once

#include <QtGlobal>

QT_BEGIN_NAMESPACE
class QWidget;
QT_END_NAMESPACE

namespace ludus::editor
{
/// Refresh an already styled window after a preference change, without adding an event filter.
void UpdateWorkspaceStyle(QWidget* widget);
// Private presentation helper; shared light/dark brand roles; retains platform fonts and decoration.
void ApplyWorkspaceStyle(QWidget* widget);
} // namespace ludus::editor
