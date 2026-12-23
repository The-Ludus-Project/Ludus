#include "internal/reference_display_pass.h"

#include "internal/viewport_reference_capture.h"

#include <ludus/foundation/base/core.h>
#include <ludus/foundation/math/scalar.hpp>

#include <ludus/graphics/renderer/reference.hpp>

#include <QElapsedTimer>

namespace ludus::editor
{
namespace
{
using namespace foundation;
/// Rows converted between two looks at the clock: well under a millisecond at the largest capture width.
constexpr int32 ROWS_PER_BLOCK = 4;
} // namespace

bool ReferenceDisplayPass::Begin(const ViewportReferenceCapture& capture)
{
    Cancel();
    graphics::renderer::ReferenceCaptureInfo info;
    if (capture.GetInfo(info) == false)
    {
        return false;
    }
    mImage = QImage(capture.GetExtent(), QImage::Format_RGB32);
    if (mImage.isNull() == true)
    {
        mError = QStringLiteral("Could not allocate the reference display image.");
        mStatus = ReferenceDisplayPassStatus::Failed;
        return true;
    }
    mStatus = ReferenceDisplayPassStatus::Converting;
    return true;
}

ReferenceDisplayPassStatus ReferenceDisplayPass::Advance(const ViewportReferenceCapture& capture,
                                                         uint64 budgetNanoseconds)
{
    QElapsedTimer timer;
    timer.start();
    while (mStatus == ReferenceDisplayPassStatus::Converting)
    {
        const int32 rows = math::Min(ROWS_PER_BLOCK, mImage.height() - mNextRow);
        if (capture.EncodeDisplayRows(mNextRow, rows, mImage, mError) == false)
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
