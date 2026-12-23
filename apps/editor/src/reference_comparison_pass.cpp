#include "internal/reference_comparison_pass.h"

#include "internal/viewport_graph_capture.h"
#include "internal/viewport_reference_capture.h"

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/math/scalar.hpp>

#include <QElapsedTimer>

namespace ludus::editor
{
using namespace foundation;
namespace renderer = graphics::renderer;

bool ReferenceComparisonPass::Begin(const ViewportReferenceCapture& reference,
                                    const ViewportGraphCapture& capture,
                                    const ViewportDisplayTransform& display)
{
    Cancel();
    renderer::ReferenceCaptureInfo information;
    if (reference.GetInfo(information) == false || capture.GetPixels().IsEmpty() == true)
    {
        return false;
    }
    const renderer::RenderGraphCaptureInfo graph = capture.GetInfo();
    mStatus = ReferenceDisplayPassStatus::Converting;
    if (BeginGraphComparison(information,
                             reference.GetPhase() == ViewportReferencePhase::Failed,
                             capture.GetPixels(),
                             graph.Width,
                             graph.Height,
                             display,
                             mRows,
                             mError) == false)
    {
        fail();
    }
    return true;
}

bool ReferenceComparisonPass::Begin(const ViewportReferenceCapture& reference,
                                    const InspectedTexture& raster,
                                    const ViewportDisplayTransform& display)
{
    Cancel();
    renderer::ReferenceCaptureInfo information;
    if (reference.GetInfo(information) == false || raster.IsValid() == false)
    {
        return false;
    }
    mStatus = ReferenceDisplayPassStatus::Converting;
    if (BeginRasterComparison(information,
                              reference.GetPhase() == ViewportReferencePhase::Failed,
                              raster,
                              display,
                              mRows,
                              mError) == false)
    {
        fail();
    }
    return true;
}

template <typename CompareRows>
ReferenceDisplayPassStatus ReferenceComparisonPass::advance(const ViewportReferenceCapture& reference,
                                                            uint64 budgetNanoseconds,
                                                            const CompareRows& compareRows)
{
    QElapsedTimer timer;
    timer.start();
    while (mStatus == ReferenceDisplayPassStatus::Converting)
    {
        const uint32 height = mRows.Comparison.Height;
        const uint32 rows = math::Min(static_cast<uint32>(REFERENCE_DISPLAY_ROWS_PER_BLOCK), height - mRows.NextRow);
        if (mReferenceRows.TryResize(usize{mRows.Comparison.Width} * rows) == false)
        {
            mError = QStringLiteral("Could not allocate rows of the reference image.");
            fail();
            break;
        }
        if (reference.CopyPixelRows(static_cast<int32>(mRows.NextRow),
                                    static_cast<int32>(rows),
                                    {mReferenceRows.GetData(), mReferenceRows.GetSize()},
                                    mError) == false)
        {
            fail();
            break;
        }
        if (compareRows(
                BorrowedView<const renderer::ReferencePixel>(mReferenceRows.GetData(), mReferenceRows.GetSize()),
                mRows) == false)
        {
            mError = QStringLiteral("The compared images changed size during the comparison.");
            fail();
            break;
        }
        if (mRows.NextRow == height)
        {
            if (FinishComparison(mRows, mComparison, mDifference, mError) == false)
            {
                fail();
                break;
            }
            mStatus = ReferenceDisplayPassStatus::Ready;
        }
        else if (static_cast<uint64>(timer.nsecsElapsed()) >= budgetNanoseconds)
        {
            break;
        }
    }
    return mStatus;
}

ReferenceDisplayPassStatus ReferenceComparisonPass::Advance(const ViewportReferenceCapture& reference,
                                                            const ViewportGraphCapture& capture,
                                                            uint64 budgetNanoseconds)
{
    return advance(
        reference,
        budgetNanoseconds,
        [&capture](BorrowedView<const renderer::ReferencePixel> referenceRows, ReferenceComparisonRows& inoutRows) {
            return CompareGraphRows(referenceRows, capture.GetPixels(), inoutRows);
        });
}

ReferenceDisplayPassStatus ReferenceComparisonPass::Advance(const ViewportReferenceCapture& reference,
                                                            const InspectedTexture& raster,
                                                            uint64 budgetNanoseconds)
{
    return advance(
        reference,
        budgetNanoseconds,
        [&raster](BorrowedView<const renderer::ReferencePixel> referenceRows, ReferenceComparisonRows& inoutRows) {
            return CompareRasterRows(referenceRows, raster, inoutRows);
        });
}

void ReferenceComparisonPass::fail() noexcept
{
    mRows = {};
    mStatus = ReferenceDisplayPassStatus::Failed;
}

void ReferenceComparisonPass::Cancel() noexcept
{
    mRows = {};
    mDifference = {};
    mError.clear();
    mStatus = ReferenceDisplayPassStatus::Idle;
}

bool ReferenceComparisonPass::TakeResult(ReferenceComparison& outComparison, QImage& outDifference) noexcept
{
    if (mStatus != ReferenceDisplayPassStatus::Ready)
    {
        return false;
    }
    outComparison = mComparison;
    outDifference = Move(mDifference);
    Cancel();
    return true;
}
} // namespace ludus::editor
