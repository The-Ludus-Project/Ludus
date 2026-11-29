#pragma once

#include <QWidget>

QT_BEGIN_NAMESPACE
class QTabWidget;
QT_END_NAMESPACE

namespace ludus::editor
{
/// Tab in Reference Capture that measures matched raw captures on a planar receiver.
class ReferencePowerView final : public QWidget
{
public:
    ReferencePowerView(QTabWidget& inoutWorkflows, QWidget& inoutCapturePage);
};
} // namespace ludus::editor
