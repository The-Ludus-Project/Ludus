#include "internal/frame_presenter.h"
#include "internal/game_frame.h"

#include <ludus/foundation/logging/log_format.hpp>
#include <ludus/graphics/rhi/device.h>
#include <ludus/input/actions.h>
#include <ludus/input/key.h>
#include <ludus/platform/native_window.h>

namespace ludus::runtime::game_host
{
using namespace foundation;
namespace rhi = graphics::rhi;
namespace
{
LUDUS_DEFINE_LOG_CATEGORY(LOG_STARTUP, "GameHostStartup");
constexpr uint32 PRESENTER_ERROR_DOMAIN = 1;

lifecycle::StartResult MakeFailure(RunResult result) noexcept
{
    return
    {
        .Status = lifecycle::StartStatus::Failed,
        .Error = { .Domain = PRESENTER_ERROR_DOMAIN, .Value = static_cast<uint32>(result) },
    };
}
} // namespace

FramePresenter::FramePresenter() noexcept : mLifecycle(mPlan, mRecords, mJournal)
{
    constexpr usize PROVIDER_COUNT = 1;
    static constexpr StaticArray<usize, PROVIDER_COUNT> WINDOW_PROVIDER{{WINDOW}};
    static constexpr StaticArray<usize, PROVIDER_COUNT> DEVICE_PROVIDER{{DEVICE}};
    mPlan[WINDOW] =
    {
        .Id = WINDOW,
        .Name = "Window",
        .ContextOrNull = this,
        .Providers = {},
        .BeginStart = startWindow,
        .PollStart = startWindow,
        .BeginStop = stopWindow,
        .PollStop = stopWindow,
    };
    mPlan[DEVICE] =
    {
        .Id = DEVICE,
        .Name = "Device",
        .ContextOrNull = this,
        .Providers = WINDOW_PROVIDER,
        .BeginStart = startDevice,
        .PollStart = pollDevice,
        .BeginStop = stopDevice,
        .PollStop = stopDevice,
    };
    mPlan[RENDERER] =
    {
        .Id = RENDERER,
        .Name = "Renderer",
        .ContextOrNull = this,
        .Providers = DEVICE_PROVIDER,
        .BeginStart = startRenderer,
        .PollStart = pollRenderer,
        .BeginStop = stopRenderer,
        .PollStop = stopRenderer,
    };
}

FramePresenter::~FramePresenter() noexcept
{
    Stop();
}

void FramePresenter::Stop() noexcept
{
    if (mWindow.Get() != nullptr)
    {
        mWindow->DetachKeyboardSink();
    }
    const lifecycle::State state = mLifecycle.GetState();
    if (state == lifecycle::State::Idle || state == lifecycle::State::Stopped)
    {
        return;
    }
    if (state != lifecycle::State::Stopping)
    {
        mLifecycle.RequestStop();
    }
    // All three stop adapters retire synchronously within one full-plan budget.
    const lifecycle::State stopped = mLifecycle.Advance(NODE_COUNT);
    LUDUS_REQUIRE(stopped == lifecycle::State::Stopped);
}

RunResult FramePresenter::Start(Presentation mode, bool shouldDrawWorld) noexcept
{
    if (mInput.IsValid() == false || mWindow.Get() != nullptr || mHasDevice == true)
    {
        return RunResult::Internal;
    }
    if (shouldDrawWorld == true && mode != Presentation::Headless && WorldRaster::IsAvailable() == false)
    {
        LUDUS_LOG_ERROR(LOG_STARTUP, "this GameHost build has no Engine Raster World presentation for this platform");
        return RunResult::RenderingUnavailable;
    }
    mShouldDrawWorld = shouldDrawWorld;
    constexpr usize BINDING_COUNT = 5;
    constexpr StaticArray<input::Binding, BINDING_COUNT> BINDINGS{{
        { .Action = 0, .PhysicalKey = input::Key::KeyA },
        { .Action = 0, .PhysicalKey = input::Key::ArrowLeft },
        { .Action = 1, .PhysicalKey = input::Key::KeyD },
        { .Action = 1, .PhysicalKey = input::Key::ArrowRight },
        { .Action = 2, .PhysicalKey = input::Key::Space },
    }};
    if (mInput.ReplaceBindings({ .Bindings = {BINDINGS.GetData(), BINDINGS.GetSize()} }) != input::BindingStatus::Ok)
    {
        return RunResult::Internal;
    }
    if (mode == Presentation::Headless)
    {
        return RunResult::Ok;
    }
    return startOnWindow();
}

RunResult FramePresenter::startOnWindow() noexcept
{
    if (mLifecycle.Begin() != lifecycle::BeginStatus::Started)
    {
        return RunResult::Internal;
    }
    return advanceStartup();
}

RunResult FramePresenter::advanceStartup() noexcept
{
    if (mLifecycle.Advance(NODE_COUNT) == lifecycle::State::Stopping)
    {
        const lifecycle::Failure failure = mLifecycle.GetFailure();
        Stop();
        LUDUS_REQUIRE(failure.Error.Domain == PRESENTER_ERROR_DOMAIN);
        return static_cast<RunResult>(failure.Error.Value);
    }
    return RunResult::Ok;
}

lifecycle::StartResult FramePresenter::startWindow(void* context, uint64) noexcept
{
    FramePresenter& presenter = *static_cast<FramePresenter*>(context);
    if (presenter.mWindow.Get() == nullptr)
    {
        platform::WindowManager manager;
        if (manager.Initialize({}) == false ||
            manager.CreateWindow(
                { .Name = "Ludus game", .Width = game_api::GAME_WINDOW_WIDTH, .Height = game_api::GAME_WINDOW_HEIGHT },
                presenter.mWindow) == false)
        {
            return MakeFailure(RunResult::WindowUnavailable);
        }
    }
    presenter.attachKeyboardSink();
    return {};
}

lifecycle::StartResult FramePresenter::startDevice(void* context, uint64) noexcept
{
    FramePresenter& presenter = *static_cast<FramePresenter*>(context);
    rhi::DeviceDescription description;
    if (presenter.mShouldDrawWorld == true)
    {
        // The same portable Raster budgets the Editor's World viewport and the first-person player admit.
        description.Required.PortableRaster = true;
        description.Storage.ResourceBytes = graphics::renderer::RASTER_WORLD_RESOURCE_BYTES;
        description.Storage.HostBytes = graphics::renderer::RASTER_WORLD_HOST_BYTES;
    }
    const rhi::DeviceStatus created = rhi::CreateDevice(
        {
            .Name = "Ludus GameHost",
            .Version = 1,
        },
        presenter.mWindow->GetNativeWindowInfo(),
        description,
        presenter.mDevice,
        presenter.mSurface);
    if (created != rhi::DeviceStatus::Ready && created != rhi::DeviceStatus::Pending)
    {
        // A rejected or failed start publishes no handles, so there is no device to destroy.
        presenter.mDevice = {};
        presenter.mSurface = {};
        return MakeFailure(RunResult::RenderingUnavailable);
    }
    presenter.mHasDevice = true;
    presenter.mIsDeviceReady = created == rhi::DeviceStatus::Ready;
    return
    {
        .Status = presenter.mIsDeviceReady == true ? lifecycle::StartStatus::Ready : lifecycle::StartStatus::Pending,
    };
}

lifecycle::StartResult FramePresenter::pollDevice(void* context, uint64) noexcept
{
    FramePresenter& presenter = *static_cast<FramePresenter*>(context);
    rhi::DeviceInfo info;
    const rhi::DeviceStatus status = rhi::GetDeviceInfo(presenter.mDevice, info);
    if (status == rhi::DeviceStatus::Pending)
    {
        return { .Status = lifecycle::StartStatus::Pending };
    }
    if (status != rhi::DeviceStatus::Ready)
    {
        return MakeFailure(RunResult::RenderingUnavailable);
    }
    presenter.mIsDeviceReady = true;
    return {};
}

lifecycle::StartResult FramePresenter::startRenderer(void* context, uint64) noexcept
{
    FramePresenter& presenter = *static_cast<FramePresenter*>(context);
    if (presenter.mShouldDrawWorld == false)
    {
        return {};
    }
    presenter.mIsTrackingFrames = presenter.mFrames.Start(presenter.mWindow->GetNativeWindowInfo().HostedSurfaceOrNull);
    if (presenter.mIsTrackingFrames == false)
    {
        LUDUS_LOG_ERROR(LOG_STARTUP,
                        "The hosted window cannot track World frames. Restart Play with a compatible Editor.");
        return MakeFailure(RunResult::RenderingUnavailable);
    }
    // Keep lazy World preparation: only SubmitWorld polls this node, never a clear-only frame.
    return { .Status = lifecycle::StartStatus::Pending };
}

lifecycle::StartResult FramePresenter::pollRenderer(void* context, uint64) noexcept
{
    FramePresenter& presenter = *static_cast<FramePresenter*>(context);
    if (presenter.mIsWorldStarted == false)
    {
        presenter.mWorld.Start(presenter.mDevice);
        presenter.mIsWorldStarted = true;
    }
    const platform::NativeWindowInfo window = presenter.mWindow->GetNativeWindowInfo();
    const rhi::RasterStatus status = presenter.mWorld.Prepare(window.Width, window.Height);
    if (status == rhi::RasterStatus::Pending || status == rhi::RasterStatus::NotReady)
    {
        return { .Status = lifecycle::StartStatus::Pending };
    }
    if (status != rhi::RasterStatus::Ready)
    {
        LUDUS_LOG_ERROR(LOG_STARTUP,
                        "Engine Raster preparation failed ({}). Check the device and restart Play.",
                        static_cast<uint32>(status));
        return MakeFailure(RunResult::RenderingUnavailable);
    }
    return {};
}

lifecycle::StopResult FramePresenter::stopRenderer(void* context, uint64) noexcept
{
    FramePresenter& presenter = *static_cast<FramePresenter*>(context);
    presenter.mWorld.Stop();
    presenter.mIsWorldStarted = false;
    presenter.mFrames.Reset();
    presenter.mIsTrackingFrames = false;
    presenter.mWorldFrames = 0;
    presenter.mSurfacePresentedFrames = 0;
    return {};
}

lifecycle::StopResult FramePresenter::stopDevice(void* context, uint64) noexcept
{
    FramePresenter& presenter = *static_cast<FramePresenter*>(context);
    LUDUS_ASSERT(presenter.mIsWorldStarted == false && presenter.mIsTrackingFrames == false);
    if (presenter.mHasDevice == true)
    {
        static_cast<void>(rhi::DestroyDevice(presenter.mDevice));
        presenter.mHasDevice = false;
    }
    presenter.mDevice = {};
    presenter.mSurface = {};
    presenter.mIsDeviceReady = false;
    return {};
}

lifecycle::StopResult FramePresenter::stopWindow(void* context, uint64) noexcept
{
    static_cast<FramePresenter*>(context)->mWindow.Reset();
    return {};
}
} // namespace ludus::runtime::game_host
