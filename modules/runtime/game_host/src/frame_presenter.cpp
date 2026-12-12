#include "internal/frame_presenter.h"
#include "internal/game_frame.h"

#include <ludus/foundation/base/types.h>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/graphics/rhi/device.h>
#include <ludus/input/actions.h>
#include <ludus/input/key.h>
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
using ludus::foundation::float32;
using ludus::foundation::float64;
using ludus::foundation::uint32;
[[nodiscard]] bool Finite(float32 value) noexcept
{
    return ludus::foundation::math::IsFinite(value);
}
[[nodiscard]] float64 ClampColor(float32 value) noexcept
{
    return value < 0 ? 0 : (value > 1 ? 1 : static_cast<float64>(value));
}
} // namespace
FramePresenter::~FramePresenter() noexcept
{
    Stop();
}
void FramePresenter::Stop() noexcept
{
    if (mWindow)
    {
        mWindow->DetachKeyboardSink();
    }
    // The device borrows the window's native target, so it is destroyed first; that retires its primary surface.
    if (mHasDevice == true)
    {
        static_cast<void>(graphics::rhi::DestroyDevice(mDevice));
        mHasDevice = false;
    }
    mDevice = {};
    mSurface = {};
    mIsDeviceReady = false;
    mWindow.Reset();
}
RunResult FramePresenter::Start(Presentation mode) noexcept
{
    if (mInput.IsValid() == false || mWindow.Get() != nullptr || mHasDevice == true)
    {
        return RunResult::Internal;
    }
    constexpr input::Binding bindings[] = {
        { .Action = 0, .PhysicalKey = input::Key::KeyA },
        { .Action = 0, .PhysicalKey = input::Key::ArrowLeft },
        { .Action = 1, .PhysicalKey = input::Key::KeyD },
        { .Action = 1, .PhysicalKey = input::Key::ArrowRight },
        { .Action = 2, .PhysicalKey = input::Key::Space },
    };
    if (mInput.ReplaceBindings({bindings}) != input::BindingStatus::Ok)
    {
        return RunResult::Internal;
    }
    if (mode == Presentation::Headless)
    {
        return RunResult::Ok;
    }
    platform::WindowManager manager;
    if (manager.Initialize({}) == false || manager.CreateWindow(
                                               {
                                                   .Name = "Ludus game",
                                                   .Width = game_api::GAME_WINDOW_WIDTH,
                                                   .Height = game_api::GAME_WINDOW_HEIGHT,
                                               },
                                               mWindow) == false)
    {
        mWindow.Reset();
        return RunResult::WindowUnavailable;
    }
    return startOnWindow();
}
RunResult FramePresenter::startOnWindow() noexcept
{
    attachKeyboardSink();
    const RunResult started = startDevice();
    if (started != RunResult::Ok)
    {
        // Keep the first error; release the window that the failed device start left behind.
        Stop();
    }
    return started;
}
RunResult FramePresenter::startDevice() noexcept
{
    namespace rhi = graphics::rhi;
    const rhi::DeviceStatus created = rhi::CreateDevice(
        {
            .Name = "Ludus GameHost",
            .Version = 1,
        },
        mWindow->GetNativeWindowInfo(),
        rhi::DeviceDescription{},
        mDevice,
        mSurface);
    if (created != rhi::DeviceStatus::Ready && created != rhi::DeviceStatus::Pending)
    {
        // A rejected or failed start publishes no handles, so there is no device to destroy.
        mDevice = {};
        mSurface = {};
        return RunResult::RenderingUnavailable;
    }
    mHasDevice = true;
    mIsDeviceReady = created == rhi::DeviceStatus::Ready;
    return RunResult::Ok;
}
bool FramePresenter::pollDeviceReady(RunResult& outResult) noexcept
{
    namespace rhi = graphics::rhi;
    outResult = RunResult::Ok;
    if (mIsDeviceReady == true)
    {
        return true;
    }
    rhi::DeviceInfo info;
    const rhi::DeviceStatus status = rhi::GetDeviceInfo(mDevice, info);
    if (status == rhi::DeviceStatus::Ready)
    {
        mIsDeviceReady = true;
        return true;
    }
    if (status != rhi::DeviceStatus::Pending)
    {
        outResult = RunResult::RenderingUnavailable;
    }
    return false;
}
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
    RunResult startup = RunResult::Ok;
    if (pollDeviceReady(startup) == false)
    {
        return startup;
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
    ++mPresentedFrames;
    return RunResult::Ok;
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
