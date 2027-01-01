#pragma once

#include "internal/graphics_capture_controller.h"

#include <QWidget>

QT_BEGIN_NAMESPACE
class QCheckBox;
class QComboBox;
class QLabel;
class QPushButton;
QT_END_NAMESPACE

namespace ludus::editor
{
/// @brief Frame-capture controls in the Profiling window (G4).
///
/// Shows each capture target with its backend, tool and capability before arming. A target
/// the user picked stays selected by producer and generation, so a replacement asks for a
/// fresh selection; until the user picks one, the panel follows the current editor viewport.
class GraphicsCapturePanel final : public QWidget
{
    Q_OBJECT
public:
    GraphicsCapturePanel(RenderPreview* preview, QWidget* parentOrNull = nullptr);
    [[nodiscard]] GraphicsCaptureController& GetController() noexcept;
    /// Capture the selected target, as the Capture GPU Frame command does.
    void TriggerCapture();
    /// Hand off from a historical recording to the live target chooser without starting a capture.
    void FocusTarget();
    /// Open the last completed capture in its viewer; false, with the status set, when none opens.
    [[nodiscard]] bool OpenLastCapture();

private:
    void refresh();
    void selectIndex(int index);
    GraphicsCaptureController mController;
    QComboBox* mTarget;
    QLabel* mCapability;
    QLabel* mStatus;
    QPushButton* mCapture;
    QPushButton* mCancel;
    QPushButton* mReveal;
    QPushButton* mOpen;
    QCheckBox* mPlayCaptureLayer;
    QPushButton* mStandalone;
    QList<GraphicsCaptureTargetOption> mTargets;
    QString mOpenStatus;
    bool mIsUserSelection = false;
};
} // namespace ludus::editor
