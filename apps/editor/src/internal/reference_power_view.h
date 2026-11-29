#pragma once

#include <QWidget>

QT_BEGIN_NAMESPACE
class QTabWidget;
QT_END_NAMESPACE

namespace ludus::editor
{
class PreviewViewport;
class ReferenceCaptureWindow;
/// Tab in Reference Capture that measures matched raw captures on a planar receiver.
class ReferencePowerView final : public QWidget
{
public:
    ReferencePowerView(QTabWidget& inoutWorkflows,
                       QWidget& inoutCapturePage,
                       ReferenceCaptureWindow& inoutCaptureWindow,
                       PreviewViewport* viewportOrNull);

private:
    bool mIsPickingPowerInput = false;
};
} // namespace ludus::editor
