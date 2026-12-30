#include "internal/frame_presenter.h"

#include <ludus/foundation/base/types.h>
#include <ludus/foundation/logging/log_format.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/graphics/rhi/device.h>
#include <ludus/input/actions.h>
#include <ludus/input/keyboard_event.h>
#include <ludus/platform/keyboard_sink.h>
#include <ludus/platform/native_window.h>
#include <ludus/runtime/game_api/checkpoint.h>
#include <ludus/runtime/game_api/frame_clear.h>

#include <cstring>

namespace ludus::runtime::game_host
{
namespace
{
LUDUS_DEFINE_LOG_CATEGORY(LOG_PRESENTER, "GameHostPresenter");
using ludus::foundation::float32;
using ludus::foundation::float64;
using ludus::foundation::uint32;
using ludus::foundation::uint64;
[[nodiscard]] bool Finite(float32 value) noexcept
{
    return ludus::foundation::math::IsFinite(value);
}
[[nodiscard]] float64 ClampColor(float32 value) noexcept
{
    return value < 0 ? 0 : (value > 1 ? 1 : static_cast<float64>(value));
}
} // namespace
void FramePresenter::attachKeyboardSink() noexcept
{
    mWindow->AttachKeyboardSink(
    {
        .OnRecord =
            [](void* user, const input::KeyboardRecord& record) noexcept {
                (void)static_cast<input::InputSystem*>(user)->Ingest(record);
            },
        .OnReset =
            [](void* user, input::ResetReason reason, const input::FocusBaseline& baseline) noexcept {
                static_cast<input::InputSystem*>(user)->RequestReset(reason, baseline);
            },
        .UserData = &mInput,
    });
}
bool FramePresenter::Poll() noexcept
{
    if (mWindow && mWindow->HandleEvent({}) == false)
    {
        return false;
    }
    return mInput.ConsumeStep(++mInputStep) == input::StepStatus::Ok;
}
void FramePresenter::ResetInput() noexcept
{
    input::FocusBaseline baseline;
    baseline.Focused = mInput.GetKeyboardSnapshot().Focused;
    for (ludus::foundation::usize i = 1; i < input::KEY_COUNT; ++i)
    {
        baseline.Keys[i] = mInput.GetLiveDown(static_cast<input::Key>(i));
    }
    mInput.RequestReset(input::ResetReason::ExplicitLive, baseline);
}
void FramePresenter::FillInput(game_api::FrameInput& frame) const noexcept
{
    for (input::ActionId i = 0; i < 3; ++i)
    {
        input::ActionState state;
        if (mInput.GetAction(i, state) == input::ActionStatus::Ok && state.Value != 0)
        {
            frame.HeldActions |= ludus::foundation::uint32{1} << i;
        }
    }
    if (mWindow)
    {
        const platform::NativeWindowInfo window = mWindow->GetNativeWindowInfo();
        frame.Width = window.Width;
        frame.Height = window.Height;
    }
}
RunResult FramePresenter::Present(const game_api::RenderParams& render) noexcept
{
    if (Finite(render.ClearRed) == false || Finite(render.ClearGreen) == false || Finite(render.ClearBlue) == false ||
        Finite(render.ClearAlpha) == false || Finite(render.Uniform0) == false || Finite(render.Uniform1) == false ||
        Finite(render.Uniform2) == false || Finite(render.Uniform3) == false)
    {
        return RunResult::Internal;
    }
    if (mHasDevice == false)
    {
        return RunResult::Ok;
    }
    if (mIsDeviceReady == false)
    {
        const RunResult startup = advanceStartup();
        if (startup != RunResult::Ok || mIsDeviceReady == false)
        {
            return startup;
        }
    }
    namespace rhi = graphics::rhi;
    const game_api::RenderParams& clear = mClearDigest == 0 ? render : mClearConfiguration;
    const platform::NativeWindowInfo window = mWindow->GetNativeWindowInfo();
    const rhi::DeviceStatus target = rhi::SetFrameTarget(mDevice,
                                                         mSurface,
                                                         {
                                                             .Width = window.Width,
                                                             .Height = window.Height,
                                                             .Red = ClampColor(clear.ClearRed),
                                                             .Green = ClampColor(clear.ClearGreen),
                                                             .Blue = ClampColor(clear.ClearBlue),
                                                             .Alpha = ClampColor(clear.ClearAlpha),
                                                         });
    if (target == rhi::DeviceStatus::Skipped)
    {
        return RunResult::Ok;
    }
    if (target != rhi::DeviceStatus::Ready)
    {
        return RunResult::RenderingUnavailable;
    }
    // A skipped acquisition opens no frame, so there is nothing to end.
    const rhi::DeviceStatus begun = rhi::BeginFrame(mDevice, mSurface);
    if (begun == rhi::DeviceStatus::Skipped)
    {
        return RunResult::Ok;
    }
    if (begun != rhi::DeviceStatus::Ready || rhi::EndFrame(mDevice) != rhi::DeviceStatus::Ready)
    {
        return RunResult::RenderingUnavailable;
    }
    recordSubmission(0);
    ++mPresentedFrames;
    return RunResult::Ok;
}

void FramePresenter::recordSubmission(uint64 frame) noexcept
{
    namespace rhi = graphics::rhi;
    if (mIsTrackingFrames == false)
    {
        return;
    }
    // A frame reached the hosted surface when the surface counted another presented frame.
    rhi::SurfaceInfo surface;
    const bool hasSurface = rhi::GetSurfaceInfo(mDevice, mSurface, surface) == rhi::DeviceStatus::Ready;
    const bool isHostedSubmission = hasSurface == true && surface.PresentedFrames > mSurfacePresentedFrames;
    if (hasSurface == true)
    {
        mSurfacePresentedFrames = surface.PresentedFrames;
    }
    if (mFrames.RecordSubmission(frame, isHostedSubmission) == false)
    {
        LUDUS_LOG_ERROR(LOG_PRESENTER, "more World frames await the viewport than GameHost tracks");
    }
}

bool FramePresenter::TakeWorldNotice(WorldFrameNotice& outNotice) noexcept
{
    namespace rhi = graphics::rhi;
    if (mIsTrackingFrames == false)
    {
        return false;
    }
    if (mFrames.TakeNotice(outNotice) == true)
    {
        return true;
    }
    if (mHasDevice == true && mIsDeviceReady == true)
    {
        // Surface information also announces completed hosted frames without opening a frame.
        rhi::SurfaceInfo surface;
        static_cast<void>(rhi::GetSurfaceInfo(mDevice, mSurface, surface));
    }
    mFrames.Poll(IsWorldProducerIdle());
    return mFrames.TakeNotice(outNotice);
}

bool FramePresenter::HasWorldTrackingFailed() const noexcept
{
    return mFrames.HasFailed();
}

bool FramePresenter::IsWorldIdle() const noexcept
{
    return mIsTrackingFrames == false || mFrames.IsIdle();
}

RunResult FramePresenter::SubmitWorld(ludus::foundation::BorrowedView<const graphics::renderer::RenderGraphMesh> meshes,
                                      const WorldDrawable& drawable,
                                      WorldSubmission& outSubmission,
                                      uint64& outFrame) noexcept
{
    namespace rhi = graphics::rhi;
    outSubmission = WorldSubmission::Waiting;
    if (mHasDevice == false)
    {
        return RunResult::Ok;
    }
    if (mShouldDrawWorld == false)
    {
        return RunResult::RenderingUnavailable;
    }
    const bool isStarting = mLifecycle.GetState() == lifecycle::State::Starting;
    if (isStarting == true)
    {
        const RunResult startup = advanceStartup();
        if (startup != RunResult::Ok || mLifecycle.GetState() != lifecycle::State::Ready)
        {
            return startup;
        }
    }
    // The final startup poll already prepared this extent. Later resizes belong to the live renderer.
    const platform::NativeWindowInfo window = mWindow->GetNativeWindowInfo();
    const rhi::RasterStatus prepared =
        isStarting == true ? rhi::RasterStatus::Ready : mWorld.Prepare(window.Width, window.Height);
    if (prepared == rhi::RasterStatus::Pending || prepared == rhi::RasterStatus::NotReady)
    {
        return RunResult::Ok;
    }
    if (prepared != rhi::RasterStatus::Ready)
    {
        LUDUS_LOG_ERROR(LOG_PRESENTER, "Engine Raster preparation failed: {}", static_cast<uint32>(prepared));
        return RunResult::RenderingUnavailable;
    }
    const rhi::RasterStatus published = mWorld.Publish(meshes, drawable);
    if (published == rhi::RasterStatus::Pending || published == rhi::RasterStatus::NotReady)
    {
        return RunResult::Ok;
    }
    if (published != rhi::RasterStatus::Ready)
    {
        LUDUS_LOG_ERROR(LOG_PRESENTER,
                        "Engine Raster refused snapshot {}: {}",
                        drawable.Identity.Sequence,
                        static_cast<uint32>(published));
        outSubmission = WorldSubmission::Failed;
        return RunResult::Ok;
    }
    const rhi::DeviceStatus target = rhi::SetFrameTarget(mDevice,
                                                         mSurface,
                                                         {
                                                             .Width = window.Width,
                                                             .Height = window.Height,
                                                         });
    if (target == rhi::DeviceStatus::Skipped)
    {
        return RunResult::Ok;
    }
    if (target != rhi::DeviceStatus::Ready)
    {
        return RunResult::RenderingUnavailable;
    }
    // A skipped acquisition opens no frame and leaves the snapshot Ready for a later attempt.
    const rhi::DeviceStatus begun = rhi::BeginFrame(mDevice, mSurface);
    if (begun == rhi::DeviceStatus::Skipped)
    {
        return RunResult::Ok;
    }
    if (begun != rhi::DeviceStatus::Ready)
    {
        return RunResult::RenderingUnavailable;
    }
    const rhi::RasterStatus encoded = mWorld.Encode(mSurface);
    rhi::SubmissionToken completion;
    const rhi::RasterStatus ended = rhi::EndFrame(mDevice, completion);
    const rhi::RasterStatus confirmed =
        mWorld.Confirm(ended == rhi::RasterStatus::Ready ? completion : rhi::SubmissionToken{});
    if (ended != rhi::RasterStatus::Ready)
    {
        return RunResult::RenderingUnavailable;
    }
    if (encoded != rhi::RasterStatus::Ready ||
        (confirmed != rhi::RasterStatus::Ready && confirmed != rhi::RasterStatus::Pending))
    {
        LUDUS_LOG_ERROR(LOG_PRESENTER,
                        "Engine Raster could not draw snapshot {}: {}",
                        drawable.Identity.Sequence,
                        static_cast<uint32>(encoded != rhi::RasterStatus::Ready ? encoded : confirmed));
        outSubmission = WorldSubmission::Failed;
        return RunResult::Ok;
    }
    outSubmission = WorldSubmission::Submitted;
    outFrame = ++mWorldFrames;
    recordSubmission(outFrame);
    ++mPresentedFrames;
    return RunResult::Ok;
}

bool FramePresenter::IsWorldProducerIdle() noexcept
{
    return mIsWorldStarted == false || mWorld.IsProducerIdle();
}

graphics::rhi::RasterStatus FramePresenter::ReadWorldPixel(uint32 x, uint32 y, uint32& outRgb) noexcept
{
    return mIsWorldStarted == true ? mWorld.ReadPixel(x, y, outRgb) : graphics::rhi::RasterStatus::NotReady;
}

bool FramePresenter::ReplaceClearConfiguration(game_api::ByteView artifact, ludus::foundation::uint64 digest) noexcept
{
    if (artifact.Data == nullptr || artifact.Size != game_api::kFrameClearArtifactBytes ||
        std::memcmp(artifact.Data, "LCLR", 4) != 0 || game_api::ReadCheckpointUint(artifact.Data + 4, 4) != 1)
    {
        return false;
    }
    if (game_api::ComputeCheckpointDigest(artifact) != digest || digest == 0)
    {
        return false;
    }
    float32 channels[4] = {};
    for (ludus::foundation::usize i = 0; i < 4; ++i)
    {
        const auto bits = static_cast<uint32>(game_api::ReadCheckpointUint(artifact.Data + 8 + i * 4, 4));
        std::memcpy(&channels[i], &bits, sizeof(bits));
        if (Finite(channels[i]) == false || channels[i] < 0 || channels[i] > 1)
        {
            return false;
        }
    }
    game_api::RenderParams staged = {};
    staged.ClearRed = channels[0];
    staged.ClearGreen = channels[1];
    staged.ClearBlue = channels[2];
    staged.ClearAlpha = channels[3];
    // Called between frames. SetFrameTarget copies scalar values; GPU work
    // retains no pointer into this configuration. Replacing the host copy is
    // therefore the complete retirement of the old CPU configuration.
    mClearConfiguration = staged;
    mClearDigest = digest;
    return true;
}
} // namespace ludus::runtime::game_host
