#pragma once

#include <catch2/catch_test_macros.hpp>

#include <QCoreApplication>
#include <QTest>
#include <QWidget>

/// @file
/// Keyboard focus helpers for cases that open a menu or a completion list.
namespace ludus::editor::tests
{
/// Give `inoutWidget` the keyboard focus and deliver every focus change queued before the call.
///
/// Native Windows queues the focus changes of a window that was just shown, or of a dialog that was just
/// closed. Losing focus dismisses pending code assistance, and Qt closes every open popup when the application
/// is deactivated for a moment. A case that asks for a menu or a list before those events arrive therefore
/// loses it. A person's key press cannot: it reaches the widget only once the widget has focus.
inline void SettleFocus(QWidget& inoutWidget)
{
    // A dialog closed within this event-loop turn has not reported its own focus yet, so the widget still
    // appears to hold it. Deliver what is queued before reading the state.
    QCoreApplication::processEvents();
    // An activation event that native Windows delivers after the request can move the focus away again, so ask until
    // the widget has it.
    REQUIRE(QTest::qWaitFor([&inoutWidget]() {
                if (inoutWidget.hasFocus() == false)
                {
                    inoutWidget.activateWindow();
                    inoutWidget.setFocus();
                }
                return inoutWidget.hasFocus();
            }) == true);
}
} // namespace ludus::editor::tests
