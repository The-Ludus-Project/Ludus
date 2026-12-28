#pragma once

#include <ludus/foundation/base/compiler.h>

#include <QWidget>

namespace ludus::editor
{
/// Whether the window holding a widget is inside its own destructor, so nothing may be created or reparented under it.
///
/// A visible window closes itself in ~QWidget before it deletes its children. That moves the focus out of the focused
/// field, whose editingFinished commit then runs under the dying window. Keep the commit, but skip rebuilding controls
/// that the window is about to delete anyway.
///
/// Reference: The Qt Company, Qt 6.4.2, qtbase/src/widgets/kernel/qwidget.cpp, QWidget::~QWidget and
/// QWidgetPrivate::reparentFocusWidgets. The destructor clears the window's focus chain links before it closes the
/// window, and adding a child then dereferences them. A live widget is always linked, at least to itself. Later Qt
/// versions (checked: 6.8) relink the window to itself instead; adding a child there is safe and this returns false.
/// GUI thread only.
[[nodiscard]] LUDUS_INLINE bool IsWindowBeingDestroyed(const QWidget& widget)
{
    return widget.window()->nextInFocusChain() == nullptr;
}
} // namespace ludus::editor
