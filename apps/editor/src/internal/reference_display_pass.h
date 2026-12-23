#pragma once

#include <ludus/foundation/base/compiler.h>
#include <ludus/foundation/base/types.h>

#include <QImage>
#include <QSize>
#include <QString>

namespace ludus::editor
{
class ViewportReferenceCapture;
struct ViewportDisplayTransform;
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
class ViewportGraphCapture;
#endif

/// Rows a pass converts between two looks at the clock: well under a millisecond at the largest capture width.
inline constexpr foundation::int32 REFERENCE_DISPLAY_ROWS_PER_BLOCK = 4;

/// Progress of one ReferenceDisplayPass or ReferenceComparisonPass.
enum class ReferenceDisplayPassStatus : foundation::uint8
{
    /// No pass runs: none began, or it was cancelled or its image taken.
    Idle,
    /// Rows remain; Advance converts more.
    Converting,
    /// Every row is converted; the pass can hand over its result.
    Ready,
    /// An image could not be allocated or a row could not be read; GetError explains why.
    Failed,
};

/// Converts a running reference or render graph capture into its display image a few rows at a time, so a large image
/// never holds the GUI thread for a whole conversion.
///
/// The rows are the ones ViewportReferenceCapture::CopyDisplayImage or ViewportGraphCapture::MakeDisplayImage writes.
/// Samples committed or read back between two Advance calls appear only in later rows, so an image converted while the
/// capture runs can mix sample counts; a pass begun after the capture completed equals the whole-image conversion
/// exactly. The unfinished image is never exposed: keep showing the previous one until the pass is Ready. GUI thread
/// only.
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
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    /// Begin at the first row of a render graph capture's image, discarding any earlier pass.
    /// @return False, leaving the pass Idle, before the capture's first read-back; otherwise as Begin above.
    [[nodiscard]] bool Begin(const ViewportGraphCapture& capture);
    /// Convert rows of the capture passed to Begin, as Advance above.
    /// @param display Display transform of the whole image; the same for every call of one pass.
    ReferenceDisplayPassStatus Advance(const ViewportGraphCapture& capture,
                                       const ViewportDisplayTransform& display,
                                       foundation::uint64 budgetNanoseconds);
#endif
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
    /// Allocate an image of extent and start at its first row.
    void begin(const QSize& extent);
    /// encodeRows(firstRow, rowCount, inoutImage, outError) writes rows of the image.
    template <typename EncodeRows>
    ReferenceDisplayPassStatus advance(foundation::uint64 budgetNanoseconds, const EncodeRows& encodeRows);
    QImage mImage;
    QString mError;
    foundation::int32 mNextRow = 0;
    ReferenceDisplayPassStatus mStatus = ReferenceDisplayPassStatus::Idle;
};
} // namespace ludus::editor
