#pragma once

// Find controls by name and act on the next modal dialog of the Rendering workspace.

#include <ludus/foundation/base/types.h>

#include <QApplication>
#include <QObject>
#include <QString>
#include <QTimer>
#include <QWidget>
#include <catch2/catch_test_macros.hpp>

namespace ludus::editor::render_script_tests
{
template <typename Widget>
Widget& Find(QWidget& inoutParent, const char* name)
{
    Widget* foundOrNull = inoutParent.findChild<Widget*>(QString::fromLatin1(name));
    INFO(name);
    REQUIRE(foundOrNull != nullptr);
    return *foundOrNull;
}

/// Run act on the next modal of a type once it is open.
template <typename Dialog, typename Act>
void OnNextModal(QObject& inoutContext, Act act)
{
    QTimer* timer = new QTimer(&inoutContext);
    QObject::connect(timer, &QTimer::timeout, &inoutContext, [timer, act]() {
        Dialog* dialogOrNull = qobject_cast<Dialog*>(QApplication::activeModalWidget());
        if (dialogOrNull != nullptr)
        {
            timer->stop();
            timer->deleteLater();
            act(*dialogOrNull);
        }
    });
    timer->start(1);
}
} // namespace ludus::editor::render_script_tests
