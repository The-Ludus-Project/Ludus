#pragma once

#include <QtGlobal>

QT_BEGIN_NAMESPACE
class QDialog;
class QWidget;
QT_END_NAMESPACE

namespace ludus::editor
{
struct ShaderStyleInput;

/// Make a window-modal inspector from an owned snapshot. The caller owns the dialog through its parent.
[[nodiscard]] QDialog* CreateShaderStyleInspector(const ShaderStyleInput& input, QWidget& inoutParent);
} // namespace ludus::editor
