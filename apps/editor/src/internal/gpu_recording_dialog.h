#pragma once

#include "internal/gpu_recording.h"

#include <QDialog>

QT_BEGIN_NAMESPACE
class QComboBox;
class QLabel;
class QPlainTextEdit;
class QPushButton;
class QTreeWidget;
QT_END_NAMESPACE

namespace ludus::editor
{
/// Nonmodal viewer. Owns one pinned recording and has no reference to live graph or shader documents.
class GpuRecordingDialog final : public QDialog
{
public:
    explicit GpuRecordingDialog(QWidget* parentOrNull);
    /// Failed loads retain the currently pinned recording.
    void Load(const QString& path);
    /// Verify the file for the selected pass or stage before displaying its read-only contents.
    void RevealSource(const QString& path);
    /// Focus the existing Profiling panel capture controls without arming a new capture.
    [[nodiscard]] QPushButton* GetCaptureButton() const noexcept;

private:
    void showFrame(int index);
    void showSelection();
    QList<RecordedFrame> mFrames;
    QComboBox* mFrame;
    QTreeWidget* mScopes;
    QPlainTextEdit* mDetails;
    QLabel* mMessage;
    QPushButton* mSource;
    QPushButton* mCapture;
    QString mDirectory;
};
} // namespace ludus::editor
