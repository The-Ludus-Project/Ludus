#pragma once

#include "internal/graphics_capture_panel.h"
#include "internal/profiling_controller.h"

#include <QWidget>

QT_BEGIN_NAMESPACE
class QAction;
class QComboBox;
class QLabel;
class QLineEdit;
class QPushButton;
QT_END_NAMESPACE

namespace ludus::editor
{
/// Recording controls and summary; the shared QAction supplies menu/toolbar/F9 behavior.
class ProfilingPanel final : public QWidget
{
    Q_OBJECT
public:
    ProfilingPanel(RenderPreview* preview, QAction* recordAction, QWidget* parentOrNull = nullptr);
    void SetProjectRoot(const QString& root);
    /// A compact height for a bottom dock: the controls and their state, with the reference text scrolled below. The
    /// panel scrolls, so a dock may be given more or less.
    [[nodiscard]] QSize sizeHint() const override;
    [[nodiscard]] ProfilingController& GetController() noexcept;
    /// Frame-capture controls shown below the recording controls.
    [[nodiscard]] GraphicsCapturePanel& GetCapturePanel() noexcept;

private:
    void toggleRecording();
    void refresh();
    ProfilingController mController;
    QAction* mRecordAction;
    QComboBox* mMode;
    QLineEdit* mDestination;
    QLabel* mTarget;
    QLabel* mStatus;
    QPushButton* mRetry;
    QPushButton* mDiscard;
    QPushButton* mReveal;
    GraphicsCapturePanel* mCapturePanel;
    QString mProjectRoot;
};
} // namespace ludus::editor
