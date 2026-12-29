#include "internal/preview_shadow_frame.h"

#include <ludus/foundation/base/assert.hpp>

namespace ludus::editor
{
namespace rhi = graphics::rhi;
namespace renderer = graphics::renderer;

PreviewShadowSubmission PreviewShadowFrame::Submit(renderer::Renderer& inoutRenderer,
                                                   renderer::ShadowAtlas atlas,
                                                   rhi::SurfaceHandle surface) noexcept
{
    LUDUS_ASSERT(IsOpen() == false, "Retry the open shadow frame before submitting another");
    if (mRecording.Begin(surface) != rhi::RasterStatus::Ready)
    {
        return PreviewShadowSubmission::Failed;
    }
    mRecording.Record(inoutRenderer.DrawShadowAtlas(atlas));
    const rhi::RasterStatus ended = closeFrame();
    if (mRecording.IsOpen() == true)
    {
        return PreviewShadowSubmission::Open;
    }
    return ended == rhi::RasterStatus::Ready ? PreviewShadowSubmission::Submitted : PreviewShadowSubmission::Failed;
}

PreviewShadowSubmission PreviewShadowFrame::Retry() noexcept
{
    LUDUS_ASSERT(IsOpen() == true, "Only an open shadow frame has a close to retry");
    // A draw reserves the frame's submission, so the refusal that left the frame open also failed its draws.
    const rhi::RasterStatus recorded = mRecording.GetRecordingStatus();
    const rhi::RasterStatus ended = closeFrame();
    if (mRecording.IsOpen() == true)
    {
        return PreviewShadowSubmission::Open;
    }
    if (ended == rhi::RasterStatus::Ready)
    {
        return PreviewShadowSubmission::Submitted;
    }
    // Closing cleanly returns the recording failure itself; anything else is a new failure of the device.
    return recorded == rhi::RasterStatus::CapacityExceeded && ended == recorded ? PreviewShadowSubmission::Discarded
                                                                                : PreviewShadowSubmission::Failed;
}

rhi::RasterStatus PreviewShadowFrame::GetProducerStatus() const noexcept
{
    return rhi::GetStatus(mDevice, mProducer);
}

rhi::RasterStatus PreviewShadowFrame::closeFrame() noexcept
{
    rhi::SubmissionToken completion;
    const rhi::RasterStatus ended = mRecording.End(completion);
    if (mRecording.HasAcceptedSubmission() == true)
    {
        mProducer = completion;
    }
    return ended;
}
} // namespace ludus::editor
