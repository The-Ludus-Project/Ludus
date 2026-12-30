#pragma once

// The Editor preview's standalone shadow frame. The RHI owns the rule that only the producer which
// opened a frame may close it (rhi::FrameRecording); this adds what the preview must do next.

#include <ludus/foundation/base/compiler.h>
#include <ludus/foundation/base/types.h>

#include <ludus/graphics/renderer/renderer.hpp>
#include <ludus/graphics/rhi/device.h>
#include <ludus/graphics/rhi/frame_producer.h>
#include <ludus/graphics/rhi/lifetime.h>

namespace ludus::editor
{
/// Outcome of one shadow submission step.
enum class PreviewShadowSubmission : foundation::uint8
{
    /// The frame is still open because its submission could not be reserved. Call Retry before any
    /// other frame, setup or reset call on the device.
    Open,
    /// The frame closed after such a refusal, so its atlas holds no usable shadows. Prepare the
    /// atlas again and submit that one.
    Discarded,
    /// The atlas was drawn and submitted; poll GetProducerStatus before sampling it.
    Submitted,
    /// The frame could not open, record or submit for another reason. No frame is left open.
    Failed,
};

/// Draws one shadow atlas in a frame of its own and retries the close of that frame.
///
/// Ownership and lifetime: borrows the device, renderer, atlas and surface; owns no GPU resources.
/// Construction and destruction make no RHI call.
/// Thread affinity: RHI owner thread only.
class PreviewShadowFrame final
{
public:
    /// @param device Borrowed device that must outlive every later call.
    LUDUS_INLINE explicit PreviewShadowFrame(graphics::rhi::DeviceHandle device) noexcept
        : mRecording(device), mDevice(device)
    {
    }
    PreviewShadowFrame(const PreviewShadowFrame&) = delete;
    PreviewShadowFrame& operator=(const PreviewShadowFrame&) = delete;

    /// Draw the atlas in a new frame on surface and submit it.
    /// @param inoutRenderer Renderer that prepared the atlas.
    /// @param atlas Ready atlas that has not been drawn. It cannot be drawn again, whatever the outcome.
    /// @param surface Borrowed surface whose frame target is already set.
    /// @return See PreviewShadowSubmission; never Discarded.
    /// @pre IsOpen() is false.
    [[nodiscard]] PreviewShadowSubmission Submit(graphics::renderer::Renderer& inoutRenderer,
                                                 graphics::renderer::ShadowAtlas atlas,
                                                 graphics::rhi::SurfaceHandle surface) noexcept;
    /// Close the frame that Submit left open, without encoding again.
    /// @return See PreviewShadowSubmission.
    /// @pre IsOpen() is true.
    [[nodiscard]] PreviewShadowSubmission Retry() noexcept;
    /// Whether this producer owns the device's open frame.
    [[nodiscard]] LUDUS_INLINE bool IsOpen() const noexcept
    {
        return mRecording.IsOpen();
    }
    /// Completion of the last accepted shadow submission.
    /// @return rhi::GetStatus of its token; InvalidHandle before one is accepted.
    [[nodiscard]] graphics::rhi::RasterStatus GetProducerStatus() const noexcept;

private:
    [[nodiscard]] graphics::rhi::RasterStatus closeFrame() noexcept;

    graphics::rhi::FrameRecording mRecording;
    graphics::rhi::DeviceHandle mDevice;
    graphics::rhi::SubmissionToken mProducer{};
};
} // namespace ludus::editor
