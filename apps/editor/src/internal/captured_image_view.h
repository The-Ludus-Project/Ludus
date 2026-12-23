#pragma once

#include <ludus/foundation/base/compiler.h>

#include <QImage>
#include <QLabel>
#include <QSize>
#include <QString>
#include <QtGlobal>

#if !defined(Q_OS_WASM)
#    include <QFutureWatcher>
#endif

class QAction;
class QContextMenuEvent;
class QResizeEvent;

namespace ludus::editor
{
/// Write image as PNG to path through a QSaveFile, so a failed write leaves any existing file unchanged.
/// False reports the path and the file error in outError.
[[nodiscard]] bool WritePngAtomically(const QString& path, const QImage& image, QString& outError);

/// Label that shows one captured image scaled to fit while keeping the full-resolution image for the clipboard
/// and for files. Right-click offers Copy image and Save image as…; both are disabled until an image is set.
/// Native editors scale the image on a worker, because Qt's smooth scaling blocks its caller until pool threads finish:
/// the previous picture stays until the new one is ready, and only the newest image and size are shown.
/// UI-thread only.
class CapturedImageView final : public QLabel
{
    Q_OBJECT
public:
    /// fileStem names the default file of Save image as…, such as "reference" for "reference.png".
    explicit CapturedImageView(const QString& fileStem, QWidget* parentOrNull = nullptr);

    /// Show image scaled to the view; a null image clears the view and disables its actions.
    void SetImage(const QImage& image);
    /// The full-resolution image as set; null when none is shown.
    [[nodiscard]] LUDUS_INLINE const QImage& GetImage() const noexcept
    {
        return mImage;
    }
    /// Put the full-resolution image on the system clipboard. False when no image is shown.
    [[nodiscard]] bool CopyImage() const;
    /// Write the full-resolution image to path as PNG. False when no image is shown or the write fails, with
    /// the reason in outError; an existing file is then unchanged.
    [[nodiscard]] bool SaveImage(const QString& path, QString& outError) const;

Q_SIGNALS:
    /// Save image as… finished; message names the written file or why it was not written.
    void SaveReported(const QString& message);

protected:
    void contextMenuEvent(QContextMenuEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;

private:
    void saveWithDialog();
    /// Scale mImage to the view's size and show it; natively once the worker finishes.
    void showScaled();
#if !defined(Q_OS_WASM)
    /// Show the finished scaling unless the view was cleared, then scale again if the image or size changed since.
    void finishScaling();

    QFutureWatcher<QImage> mScaling;
    /// Image and size that mScaling's result shows; the key is QImage::cacheKey, unique per image content.
    qint64 mScalingImageKey = 0;
    QSize mScalingSize;
#endif

    QImage mImage;
    QString mFileStem;
    /// Folder Save image as… opens in: the Pictures folder, then the folder of the last saved image.
    QString mSaveDirectory;
    QAction* const mCopyAction;
    QAction* const mSaveAction;
};
} // namespace ludus::editor
