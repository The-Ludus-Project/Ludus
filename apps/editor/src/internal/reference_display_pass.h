#pragma once

#include <ludus/foundation/base/compiler.h>
#include <ludus/foundation/base/types.h>

#include <QImage>
#include <QString>

namespace ludus::editor
{
class ViewportReferenceCapture;

/// Progress of one ReferenceDisplayPass.
enum class ReferenceDisplayPassStatus : foundation::uint8
{
    /// No pass runs: none began, or it was cancelled or its image taken.
    Idle,
    /// Rows remain; Advance converts more.
    Converting,
    /// Every row is converted; TakeImage returns the image.
    Ready,
    /// The image could not be allocated or a row could not be read; GetError explains why.
    Failed,
};

/// Converts a running reference capture into its display image a few rows at a time, so a large image never holds
/// the GUI thread for a whole conversion.
///
/// The rows are the ones ViewportReferenceCapture::CopyDisplayImage writes. Samples committed between two Advance
/// calls appear only in later rows, so an image converted while the capture traces can mix sample counts; a pass
/// begun after the capture completed equals CopyDisplayImage exactly. The unfinished image is never exposed: keep
/// showing the previous one until the pass is Ready. GUI thread only.
class ReferenceDisplayPass final
{
public:
    /// Begin at the first row of capture's image, discarding any earlier pass.
    /// @return False, leaving the pass Idle, while the capture has no pixels to show; otherwise true, also when the
    ///         image cannot be allocated, which leaves the pass Failed.
    [[nodiscard]] bool Begin(const ViewportReferenceCapture& capture);
    /// Convert rows until budgetNanoseconds elapse or none remain. Each call converts at least one block of rows,
    /// so a pass finishes under any budget. Does nothing unless Converting.
    /// @param capture The capture passed to Begin, not restarted since.
    /// @return The resulting status.
    ReferenceDisplayPassStatus Advance(const ViewportReferenceCapture& capture, foundation::uint64 budgetNanoseconds);
    /// Discard the pass and its image; Idle afterwards. Idempotent.
    void Cancel() noexcept;
    /// Hand over the finished image and return to Idle.
    /// @return The image when Ready; a null image, leaving the pass unchanged, otherwise.
    [[nodiscard]] QImage TakeImage() noexcept;

    [[nodiscard]] LUDUS_INLINE ReferenceDisplayPassStatus GetStatus() const noexcept
    {
        return mStatus;
    }
    /// Why the pass is Failed; empty otherwise.
    [[nodiscard]] LUDUS_INLINE const QString& GetError() const noexcept
    {
        return mError;
    }

private:
    QImage mImage;
    QString mError;
    foundation::int32 mNextRow = 0;
    ReferenceDisplayPassStatus mStatus = ReferenceDisplayPassStatus::Idle;
};
} // namespace ludus::editor
