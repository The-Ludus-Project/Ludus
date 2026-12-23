#pragma once

#include <ludus/foundation/base/compiler.h>
#include <ludus/foundation/base/types.h>

#include <ludus/foundation/containers/array.hpp>

#include <ludus/graphics/renderer/reference.hpp>

#include "internal/reference_comparison.h"
#include "internal/reference_display_pass.h"

#include <QImage>
#include <QString>

namespace ludus::editor
{
class ViewportGraphCapture;
class ViewportReferenceCapture;

/// Compares a running reference capture with a render graph capture or one raster frame a few rows at a time, so a
/// large image never holds the GUI thread for a whole comparison.
///
/// The result is the one CompareGraphCaptureWithReference or CompareRasterWithReference gives for the same pixels.
/// Samples committed or read back between two Advance calls count only in later rows; a pass begun after both sides
/// completed equals the whole-image comparison exactly. GUI thread only.
class ReferenceComparisonPass final
{
public:
    /// Begin comparing with a graph capture at the first row, discarding any earlier pass.
    /// @param display Display transform for the visible-difference test and difference image.
    /// @return False, leaving the pass Idle, while either side has no pixels; otherwise true, also when the images
    ///         cannot be compared, which leaves the pass Failed.
    [[nodiscard]] bool Begin(const ViewportReferenceCapture& reference,
                             const ViewportGraphCapture& capture,
                             const ViewportDisplayTransform& display);
    /// Begin comparing with one raster frame, as above.
    [[nodiscard]] bool Begin(const ViewportReferenceCapture& reference,
                             const InspectedTexture& raster,
                             const ViewportDisplayTransform& display);
    /// Compare rows until budgetNanoseconds elapse or none remain. Each call compares at least one block of rows, so
    /// a pass finishes under any budget. Does nothing unless Converting.
    /// @param reference The capture passed to Begin, not restarted since; likewise the other image.
    /// @return The resulting status.
    ReferenceDisplayPassStatus Advance(const ViewportReferenceCapture& reference,
                                       const ViewportGraphCapture& capture,
                                       foundation::uint64 budgetNanoseconds);
    /// Compare rows with the raster frame passed to Begin, as above.
    ReferenceDisplayPassStatus Advance(const ViewportReferenceCapture& reference,
                                       const InspectedTexture& raster,
                                       foundation::uint64 budgetNanoseconds);
    /// Discard the pass; Idle afterwards. Idempotent.
    void Cancel() noexcept;
    /// Hand over the finished comparison and return to Idle.
    /// @return False, leaving the outputs and the pass unchanged, unless Ready.
    [[nodiscard]] bool TakeResult(ReferenceComparison& outComparison, QImage& outDifference) noexcept;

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
    void fail() noexcept;
    /// compareRows(referenceRows, inoutRows) compares the next rows with the other image.
    template <typename CompareRows>
    ReferenceDisplayPassStatus advance(const ViewportReferenceCapture& reference,
                                       foundation::uint64 budgetNanoseconds,
                                       const CompareRows& compareRows);
    ReferenceComparisonRows mRows;
    /// Reference means of the block being compared.
    foundation::Array<graphics::renderer::ReferencePixel> mReferenceRows;
    ReferenceComparison mComparison;
    QImage mDifference;
    QString mError;
    ReferenceDisplayPassStatus mStatus = ReferenceDisplayPassStatus::Idle;
};
} // namespace ludus::editor
