#include "internal/reference_display_pass.h"

#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
#    include "internal/viewport_graph_capture.h"
#endif
#include "internal/viewport_reference_capture.h"

#include <ludus/foundation/base/core.h>
#include <ludus/foundation/math/scalar.hpp>

#include <ludus/graphics/renderer/reference.hpp>

#include <QElapsedTimer>

namespace ludus::editor
{
using namespace foundation;

void ReferenceDisplayPass::begin(const QSize& extent)
{
    mImage = QImage(extent, QImage::Format_RGB32);
    if (mImage.isNull() == true)
    {
        mError = QStringLiteral("Could not allocate the capture's display image.");
        mStatus = ReferenceDisplayPassStatus::Failed;
        return;
    }
    mStatus = ReferenceDisplayPassStatus::Converting;
}

template <typename EncodeRows>
ReferenceDisplayPassStatus ReferenceDisplayPass::advance(uint64 budgetNanoseconds, const EncodeRows& encodeRows)
{
    QElapsedTimer timer;
    timer.start();
    while (mStatus == ReferenceDisplayPassStatus::Converting)
    {
        const int32 rows = math::Min(REFERENCE_DISPLAY_ROWS_PER_BLOCK, mImage.height() - mNextRow);
        if (encodeRows(mNextRow, rows, mImage, mError) == false)
        {
            mImage = {};
            mStatus = ReferenceDisplayPassStatus::Failed;
            break;
        }
        mNextRow += rows;
        if (mNextRow == mImage.height())
        {
            mStatus = ReferenceDisplayPassStatus::Ready;
        }
        else if (static_cast<uint64>(timer.nsecsElapsed()) >= budgetNanoseconds)
        {
            break;
        }
    }
    return mStatus;
}

bool ReferenceDisplayPass::Begin(const ViewportReferenceCapture& capture)
{
    Cancel();
    graphics::renderer::ReferenceCaptureInfo info;
    if (capture.GetInfo(info) == false)
    {
        return false;
    }
    begin(capture.GetExtent());
    return true;
}

ReferenceDisplayPassStatus ReferenceDisplayPass::Advance(const ViewportReferenceCapture& capture,
                                                         uint64 budgetNanoseconds)
{
    return advance(budgetNanoseconds,
                   [&capture](int32 firstRow, int32 rowCount, QImage& inoutImage, QString& outError) {
                       return capture.EncodeDisplayRows(firstRow, rowCount, inoutImage, outError);
                   });
}

#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
bool ReferenceDisplayPass::Begin(const ViewportGraphCapture& capture)
{
    Cancel();
    if (capture.GetPixels().IsEmpty() == true)
    {
        return false;
    }
    const graphics::renderer::RenderGraphCaptureInfo info = capture.GetInfo();
    begin(QSize(static_cast<int32>(info.Width), static_cast<int32>(info.Height)));
    return true;
}

ReferenceDisplayPassStatus ReferenceDisplayPass::Advance(const ViewportGraphCapture& capture,
                                                         const ViewportDisplayTransform& display,
                                                         uint64 budgetNanoseconds)
{
    return advance(budgetNanoseconds,
                   [&capture, &display](int32 firstRow, int32 rowCount, QImage& inoutImage, QString& outError) {
                       return capture.EncodeDisplayRows(display, firstRow, rowCount, inoutImage, outError);
                   });
}
#endif

void ReferenceDisplayPass::Cancel() noexcept
{
    mImage = {};
    mError.clear();
    mNextRow = 0;
    mStatus = ReferenceDisplayPassStatus::Idle;
}

QImage ReferenceDisplayPass::TakeImage() noexcept
{
    if (mStatus != ReferenceDisplayPassStatus::Ready)
    {
        return {};
    }
    QImage image = Move(mImage);
    Cancel();
    return image;
}
} // namespace ludus::editor
