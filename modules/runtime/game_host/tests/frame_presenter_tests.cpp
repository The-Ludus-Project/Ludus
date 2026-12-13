// FramePresenter on explicit device and surface handles (ADR 0028, "Explicit device and surface").
// The headless profile and startup rollback need no GPU. The clear-only, skipped-acquisition and
// teardown-order cases draw to a headless frame target and skip where no device starts.
#include "internal/frame_presenter.h"

#include <ludus/foundation/base/core.h>
#include <ludus/foundation/base/pointer.hpp>
#include <ludus/foundation/base/types.h>
#include <ludus/graphics/rhi/device.h>
#include <ludus/platform/base/window.h>
#include <ludus/platform/native_window.h>
#include <ludus/runtime/game_api/services.h>
#include <ludus/runtime/game_host/host.h>

#include <catch2/catch_test_macros.hpp>

#include <limits>
#include <new>

namespace ludus::runtime::game_host::tests
{
using namespace foundation;
namespace rhi = graphics::rhi;

struct FramePresenterAccess
{
    static RunResult StartOnWindow(FramePresenter& inoutPresenter, core::UniquePtr<platform::Window> window) noexcept
    {
        inoutPresenter.mWindow = core::Move(window);
        return inoutPresenter.startOnWindow();
    }
    static bool HasWindow(const FramePresenter& presenter) noexcept
    {
        return presenter.mWindow.Get() != nullptr;
    }
    static rhi::DeviceHandle GetDevice(const FramePresenter& presenter) noexcept
    {
        return presenter.mDevice;
    }
    static rhi::SurfaceHandle GetSurface(const FramePresenter& presenter) noexcept
    {
        return presenter.mSurface;
    }
};

namespace
{
constexpr uint32 TARGET_WIDTH = 64;
constexpr uint32 TARGET_HEIGHT = 48;

/// What the presenter's window saw when the presenter released it.
struct WindowTrace
{
    bool IsDestroyed = false;
    /// Status of the presenter's device, queried while the window is being destroyed.
    rhi::DeviceStatus DeviceAtDestruction = rhi::DeviceStatus::Ready;
    rhi::DeviceHandle Device;
};

class TargetWindow final : public platform::WindowBase
{
public:
    TargetWindow(platform::WindowSystem system, WindowTrace& inoutTrace) noexcept
        : WindowBase(CreateInfo{}), mTrace(inoutTrace)
    {
        mNativeWindowInfo.System = system;
        mNativeWindowInfo.Width = TARGET_WIDTH;
        mNativeWindowInfo.Height = TARGET_HEIGHT;
    }
    ~TargetWindow() override
    {
        rhi::DeviceInfo info;
        mTrace.DeviceAtDestruction = rhi::GetDeviceInfo(mTrace.Device, info);
        mTrace.IsDestroyed = true;
    }
    bool HandleEvent(const Event&) noexcept override
    {
        return true;
    }
    /// Give the target its test extent, or a zero extent that skips acquisition.
    void SetHasArea(bool hasArea) noexcept
    {
        mNativeWindowInfo.Width = hasArea == true ? TARGET_WIDTH : 0;
        mNativeWindowInfo.Height = hasArea == true ? TARGET_HEIGHT : 0;
    }

private:
    WindowTrace& mTrace;
};

TargetWindow* MakeWindow(platform::WindowSystem system, WindowTrace& inoutTrace)
{
    TargetWindow* windowOrNull = new (std::nothrow) TargetWindow(system, inoutTrace);
    REQUIRE(windowOrNull != nullptr);
    return windowOrNull;
}

/// Transfer a test window to the presenter's owner type. The caller's typed pointer stays usable as a borrow.
core::UniquePtr<platform::Window> AdoptWindow(TargetWindow* window) noexcept
{
    platform::Window* owned = window;
    return core::UniquePtr<platform::Window>(owned);
}

/// Start a presenter on a headless frame target, or skip the case where no device can start.
TargetWindow& StartOnHeadlessTarget(FramePresenter& inoutPresenter, WindowTrace& inoutTrace)
{
    REQUIRE(inoutPresenter.Start(Presentation::Headless) == RunResult::Ok);
    TargetWindow* window = MakeWindow(platform::WindowSystem::Headless, inoutTrace);
    if (FramePresenterAccess::StartOnWindow(inoutPresenter, AdoptWindow(window)) != RunResult::Ok)
    {
        SKIP("[capability-unavailable:portable-raster] No graphics device starts on a headless frame target");
    }
    inoutTrace.Device = FramePresenterAccess::GetDevice(inoutPresenter);
    return *window;
}

rhi::SurfaceInfo GetSurfaceInfo(const FramePresenter& presenter)
{
    rhi::SurfaceInfo info;
    REQUIRE(rhi::GetSurfaceInfo(FramePresenterAccess::GetDevice(presenter),
                                FramePresenterAccess::GetSurface(presenter),
                                info) == rhi::DeviceStatus::Ready);
    return info;
}

bool IsFrameOpen(const FramePresenter& presenter)
{
    rhi::DeviceInfo info;
    REQUIRE(rhi::GetDeviceInfo(FramePresenterAccess::GetDevice(presenter), info) == rhi::DeviceStatus::Ready);
    return info.FrameOpen;
}
} // namespace

TEST_CASE("a headless presenter acquires neither a window nor a device", "[presenter][headless]")
{
    FramePresenter presenter;
    REQUIRE(presenter.Start(Presentation::Headless) == RunResult::Ok);
    CHECK(presenter.Windowed() == false);
    CHECK(FramePresenterAccess::HasWindow(presenter) == false);
    CHECK(FramePresenterAccess::GetDevice(presenter) == rhi::DeviceHandle{});
    CHECK(presenter.IsWindowVisible() == true);

    // The clear-only values are still validated, and nothing is presented.
    CHECK(presenter.Present({}) == RunResult::Ok);
    game_api::RenderParams invalid;
    invalid.ClearGreen = std::numeric_limits<float32>::quiet_NaN();
    CHECK(presenter.Present(invalid) == RunResult::Internal);
    CHECK(presenter.PresentedFrames() == 0);
}

TEST_CASE("a failed device start keeps its error and releases the window", "[presenter][rollback]")
{
    WindowTrace trace;
    FramePresenter presenter;
    REQUIRE(presenter.Start(Presentation::Headless) == RunResult::Ok);
    // A hosted window without a surface channel is rejected by every backend before any GPU work.
    TargetWindow* window = MakeWindow(platform::WindowSystem::Hosted, trace);
    CHECK(FramePresenterAccess::StartOnWindow(presenter, AdoptWindow(window)) == RunResult::RenderingUnavailable);
    CHECK(trace.IsDestroyed == true);
    CHECK(presenter.Windowed() == false);
    CHECK(FramePresenterAccess::HasWindow(presenter) == false);
    CHECK(FramePresenterAccess::GetDevice(presenter) == rhi::DeviceHandle{});
    CHECK(FramePresenterAccess::GetSurface(presenter) == rhi::SurfaceHandle{});

    // The presenter is headless again: it validates and presents nothing.
    CHECK(presenter.Present({}) == RunResult::Ok);
    CHECK(presenter.PresentedFrames() == 0);
    presenter.Stop();
    CHECK(presenter.Windowed() == false);
}

TEST_CASE("the clear-only path presents on the explicit device and surface", "[presenter][gpu]")
{
    WindowTrace trace;
    FramePresenter presenter;
    static_cast<void>(StartOnHeadlessTarget(presenter, trace));
    REQUIRE(presenter.Windowed() == true);

    game_api::RenderParams render;
    render.ClearBlue = 1;
    for (uint64 frame = 1; frame <= 3; ++frame)
    {
        CAPTURE(frame);
        REQUIRE(presenter.Present(render) == RunResult::Ok);
        CHECK(presenter.PresentedFrames() == frame);
        CHECK(GetSurfaceInfo(presenter).SubmittedFrames == frame);
        CHECK(IsFrameOpen(presenter) == false);
    }
    render.Uniform3 = std::numeric_limits<float32>::infinity();
    CHECK(presenter.Present(render) == RunResult::Internal);
    CHECK(GetSurfaceInfo(presenter).SubmittedFrames == 3);
}

TEST_CASE("a skipped acquisition opens no frame and presents nothing", "[presenter][gpu]")
{
    WindowTrace trace;
    FramePresenter presenter;
    TargetWindow& window = StartOnHeadlessTarget(presenter, trace);
    REQUIRE(presenter.Present({}) == RunResult::Ok);
    REQUIRE(presenter.PresentedFrames() == 1);

    // A zero-size target skips acquisition; the loop continues without a frame.
    window.SetHasArea(false);
    for (int32 attempt = 0; attempt < 3; ++attempt)
    {
        CAPTURE(attempt);
        CHECK(presenter.Present({}) == RunResult::Ok);
        CHECK(presenter.PresentedFrames() == 1);
        CHECK(GetSurfaceInfo(presenter).SubmittedFrames == 1);
        CHECK(IsFrameOpen(presenter) == false);
    }

    window.SetHasArea(true);
    CHECK(presenter.Present({}) == RunResult::Ok);
    CHECK(presenter.PresentedFrames() == 2);
    CHECK(GetSurfaceInfo(presenter).SubmittedFrames == 2);
}

TEST_CASE("stopping destroys the device before releasing the window", "[presenter][gpu]")
{
    WindowTrace trace;
    FramePresenter presenter;
    static_cast<void>(StartOnHeadlessTarget(presenter, trace));
    REQUIRE(presenter.Present({}) == RunResult::Ok);
    const rhi::DeviceHandle device = FramePresenterAccess::GetDevice(presenter);

    presenter.Stop();
    CHECK(trace.IsDestroyed == true);
    CHECK(trace.DeviceAtDestruction == rhi::DeviceStatus::InvalidHandle);
    CHECK(presenter.Windowed() == false);
    CHECK(FramePresenterAccess::GetDevice(presenter) == rhi::DeviceHandle{});
    rhi::DeviceInfo info;
    CHECK(rhi::GetDeviceInfo(device, info) == rhi::DeviceStatus::InvalidHandle);

    // Stop is idempotent, and a stopped presenter presents nothing.
    presenter.Stop();
    CHECK(presenter.Present({}) == RunResult::Ok);
    CHECK(presenter.PresentedFrames() == 1);
}
} // namespace ludus::runtime::game_host::tests
