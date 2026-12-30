// FramePresenter on explicit device and surface handles (ADR 0028, "Explicit device and surface").
// The headless profile and startup rollback need no GPU. The clear-only, skipped-acquisition and
// teardown-order cases draw to a headless frame target and skip where no device starts.
#include "internal/frame_presenter.h"
#include "internal/host_session.h"

#include <ludus/foundation/base/core.h>
#include <ludus/foundation/base/pointer.hpp>
#include <ludus/foundation/base/types.h>
#include <ludus/graphics/rhi/device.h>
#include <ludus/platform/base/window.h>
#include <ludus/platform/hosted_surface.h>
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
    static lifecycle::Report GetReport(const FramePresenter& presenter) noexcept
    {
        return presenter.mLifecycle.GetReport();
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
    usize Destructions = 0;
    /// Status of the presenter's device, queried while the window is being destroyed.
    rhi::DeviceStatus DeviceAtDestruction = rhi::DeviceStatus::Ready;
    rhi::DeviceHandle Device;
};

// Reject the renderer's first dependency after the actual device was acquired.
class RefusingChannel final : public platform::HostedSurfaceChannel
{
public:
    RefusingChannel(FramePresenter& inoutPresenter, WindowTrace& inoutTrace) noexcept
        : mPresenter(inoutPresenter), mTrace(inoutTrace)
    {
    }
    bool TrackFrames() noexcept override
    {
        ++Attempts;
        mTrace.Device = FramePresenterAccess::GetDevice(mPresenter);
        return false;
    }
    platform::HostedSurfaceStatus PublishImages(platform::HostedSurfaceImages&) noexcept override
    {
        return platform::HostedSurfaceStatus::Unavailable;
    }
    platform::HostedSurfaceStatus Present(uint32, uint32, uint64) noexcept override
    {
        return platform::HostedSurfaceStatus::Unavailable;
    }
    platform::HostedSurfaceStatus TakeRelease(platform::HostedImageRelease&) noexcept override
    {
        return platform::HostedSurfaceStatus::Unavailable;
    }
    bool TryGetConsumerAdapter(platform::HostedAdapterIdentity&) const noexcept override
    {
        return false;
    }
    usize Attempts = 0;

private:
    FramePresenter& mPresenter;
    WindowTrace& mTrace;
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
        ++mTrace.Destructions;
    }
    void SetChannel(RefusingChannel& inoutChannel) noexcept
    {
        mNativeWindowInfo.HostedSurfaceOrNull = &inoutChannel;
    }
    bool HandleEvent(const Event&) noexcept override
    {
        if (SessionOrNull != nullptr && PresenterOrNull != nullptr && HasReloaded == false &&
            PresenterOrNull->PresentedFrames() == 1)
        {
            HasReloaded = true;
            AllocationsBefore = SessionOrNull->OutstandingHostAllocations();
            Rejection = SessionOrNull->ReloadTo(LUDUS_FIXTURE_REJECTED_PATH, 2);
            AllocationsAfter = SessionOrNull->OutstandingHostAllocations();
            HasResumed = SessionOrNull->State() == PlayState::Running && SessionOrNull->ActiveGeneration() == 1;
        }
        return true;
    }
    HostSession* SessionOrNull = nullptr;
    FramePresenter* PresenterOrNull = nullptr;
    bool HasReloaded = false;
    bool HasResumed = false;
    uint64 AllocationsBefore = 0;
    uint64 AllocationsAfter = 0;
    protocol::CommandStatus Rejection = protocol::CommandStatus::Ok;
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
    CHECK(FramePresenterAccess::GetReport(presenter).RunnerState == lifecycle::State::Idle);
    CHECK(FramePresenterAccess::GetReport(presenter).AttemptedCount == 0);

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

TEST_CASE("World tracking startup failure retires the acquired device before its window", "[presenter][rollback][gpu]")
{
    WindowTrace trace;
    FramePresenter presenter;
    RefusingChannel channel(presenter, trace);
    REQUIRE(presenter.Start(Presentation::Headless, true) == RunResult::Ok);
    TargetWindow* window = MakeWindow(platform::WindowSystem::Headless, trace);
    window->SetChannel(channel);
    const RunResult result = FramePresenterAccess::StartOnWindow(presenter, AdoptWindow(window));
    const lifecycle::Report report = FramePresenterAccess::GetReport(presenter);
    if (report.PrimaryFailure.NodeId == 1 && result == RunResult::RenderingUnavailable)
    {
        SKIP("[capability-unavailable:portable-raster] Cannot acquire a World device on the headless target");
    }
    REQUIRE(result == RunResult::RenderingUnavailable);
    CHECK(report.Primary == lifecycle::Outcome::StartFailed);
    CHECK(report.PrimaryFailure.NodeId == 2);
    CHECK(report.PrimaryFailure.Source == lifecycle::FailureSource::BeginStart);
    CHECK(report.PrimaryFailure.Error.Value == static_cast<uint32>(result));
    CHECK(report.AttemptedCount == 3);
    CHECK(report.StoppedCount == 3);
    CHECK(report.Cleanup == lifecycle::CleanupOutcome::Complete);
    CHECK(channel.Attempts == 1);
    CHECK(trace.Device != rhi::DeviceHandle{});
    CHECK(trace.DeviceAtDestruction == rhi::DeviceStatus::InvalidHandle);
    CHECK(trace.Destructions == 1);
    CHECK(presenter.Windowed() == false);
    presenter.Stop();
    CHECK(FramePresenterAccess::GetReport(presenter).PrimaryFailure.Error.Value == static_cast<uint32>(result));
    CHECK(trace.Destructions == 1);
}

TEST_CASE("lazy World startup can stop before the first drawable or roll back a failed poll",
          "[presenter][rollback][gpu]")
{
    WindowTrace trace;
    FramePresenter presenter;
    REQUIRE(presenter.Start(Presentation::Headless, true) == RunResult::Ok);
    TargetWindow* window = MakeWindow(platform::WindowSystem::Headless, trace);
    const RunResult result = FramePresenterAccess::StartOnWindow(presenter, AdoptWindow(window));
    if (result == RunResult::RenderingUnavailable &&
        FramePresenterAccess::GetReport(presenter).PrimaryFailure.NodeId == 1)
    {
        SKIP("[capability-unavailable:portable-raster] Cannot acquire a World device on the headless target");
    }
    REQUIRE(result == RunResult::Ok);
    trace.Device = FramePresenterAccess::GetDevice(presenter);
    REQUIRE(FramePresenterAccess::GetReport(presenter).RunnerState == lifecycle::State::Starting);
    SECTION("stop while the renderer awaits a snapshot")
    {
        presenter.Stop();
        CHECK(FramePresenterAccess::GetReport(presenter).Primary == lifecycle::Outcome::Cancelled);
    }
    SECTION("the first poll needs the engine Raster programs")
    {
        // Supplying the test window bypasses the production profile's early availability check.
        if (WorldRaster::IsAvailable() == false)
        {
            WorldSubmission submission{};
            uint64 frame = 0;
            REQUIRE(presenter.SubmitWorld({}, {}, submission, frame) == RunResult::RenderingUnavailable);
            const lifecycle::Report failure = FramePresenterAccess::GetReport(presenter);
            CHECK(failure.PrimaryFailure.NodeId == 2);
            CHECK(failure.PrimaryFailure.Source == lifecycle::FailureSource::PollStart);
            CHECK(failure.Cleanup == lifecycle::CleanupOutcome::Complete);
        }
    }
    presenter.Stop();
    CHECK(FramePresenterAccess::GetReport(presenter).StoppedCount == 3);
    CHECK(trace.Destructions == 1);
    CHECK(trace.DeviceAtDestruction == rhi::DeviceStatus::InvalidHandle);
}

TEST_CASE("a rejected checkpoint resumes the drawing game on the same presenter", "[presenter][reload][gpu]")
{
    WindowTrace trace;
    FramePresenter presenter;
    TargetWindow& window = StartOnHeadlessTarget(presenter, trace);
    HostSession session(1, 1, -1);
    REQUIRE(session.LoadInitial(LUDUS_FIXTURE_A_PATH));
    window.SessionOrNull = &session;
    window.PresenterOrNull = &presenter;
    const rhi::SurfaceHandle surface = FramePresenterAccess::GetSurface(presenter);
    const lifecycle::Report before = FramePresenterAccess::GetReport(presenter);
    REQUIRE(before.RunnerState == lifecycle::State::Ready);
    REQUIRE(session.RunLoop(2, &presenter) == RunResult::Ok);
    REQUIRE(trace.Destructions == 0);
    const lifecycle::Report after = FramePresenterAccess::GetReport(presenter);
    CHECK(after.Generation == before.Generation);
    CHECK(after.RunnerState == lifecycle::State::Ready);
    CHECK(after.StoppedCount == 0);
    CHECK(window.HasReloaded == true);
    CHECK(window.Rejection == protocol::CommandStatus::ReloadRejected);
    CHECK(window.HasResumed == true);
    CHECK(window.AllocationsBefore == 1);
    CHECK(window.AllocationsAfter == window.AllocationsBefore);
    CHECK(session.SimTicks() == 2);
    CHECK(presenter.PresentedFrames() == 2);
    CHECK(FramePresenterAccess::GetDevice(presenter) == trace.Device);
    CHECK(FramePresenterAccess::GetSurface(presenter) == surface);
    CHECK(GetSurfaceInfo(presenter).SubmittedFrames == 2);
    presenter.Stop();
    presenter.Stop();
    const lifecycle::Report stopped = FramePresenterAccess::GetReport(presenter);
    CHECK(stopped.AttemptedCount == 3);
    CHECK(stopped.StoppedCount == 3);
    CHECK(stopped.Cleanup == lifecycle::CleanupOutcome::Complete);
    CHECK(trace.Destructions == 1);
    CHECK(trace.DeviceAtDestruction == rhi::DeviceStatus::InvalidHandle);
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
