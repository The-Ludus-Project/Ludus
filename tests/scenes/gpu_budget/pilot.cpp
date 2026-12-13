#include "internal/frame_renderer.h"
#include <ludus/foundation/threading/thread.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/graphics/rhi/measurement.h>
#include <ludus/platform/base/window.h>

#include <cstdio>
#include <string_view>
#include <time.h>

namespace
{
using namespace ludus;
using namespace world_demo;
namespace rhi = graphics::rhi;
namespace rr = graphics::renderer;
namespace ft = foundation::time;
using RasterStatus = rhi::RasterStatus;
constexpr uint32 LOGICAL_WIDTH = 480;
constexpr uint32 LOGICAL_HEIGHT = 320;
constexpr uint32 BASE_WIDTH = LOGICAL_WIDTH * 2;
constexpr uint32 BASE_HEIGHT = LOGICAL_HEIGHT * 2;
constexpr uint32 WARM_FRAMES = 300;
constexpr uint32 COUNTED_FRAMES = 1200;
constexpr uint32 TARGET_HZ = 60;
constexpr uint32 PIXEL_BYTES = 4;
constexpr uint64 WAIT_LIMIT = 10 * ft::NANOSECONDS_PER_SECOND;
constexpr float32 CAMERA_SCALES[]{1, 2, 1.5F};

template <typename Operation>
bool WaitFor(rhi::DeviceHandle device, Operation operation)
{
    const uint64 start = ft::NowTicks();
    do
    {
        static_cast<void>(rhi::PollLifetime(device));
        const RasterStatus status = operation();
        if (status != RasterStatus::Pending && status != RasterStatus::NotReady)
        {
            return status == RasterStatus::Ready;
        }
        threading::SleepFor(ft::Microseconds(100));
    } while (ft::NowTicks() - start < WAIT_LIMIT);
    return false;
}

bool SaveImage(FrameRenderer& inoutRenderer, rhi::DeviceHandle device)
{
    rr::ViewportFrame lease;
    rr::ViewportImage image;
    if (WaitFor(device, [&] { return inoutRenderer.Acquire(lease, image); }) == false)
    {
        return false;
    }
    static StaticArray<uint8, BASE_WIDTH * PIXEL_BYTES> row;
    const uint32 pitch = image.Width * PIXEL_BYTES;
    // A row fits the device transfer slice even for the largest pilot configuration.
    if (pitch > row.GetSize())
    {
        return false;
    }
    for (uint32 y = 0; y < image.Height; ++y)
    {
        rhi::ReadbackTicket ticket;
        const RasterStatus requested = rhi::RequestTextureReadback(device,
                                                                   image.Texture,
                                                                   { .Y = y, .Width = image.Width, .Height = 1 },
                                                                   pitch,
                                                                   ticket);
        if ((requested != RasterStatus::Ready && requested != RasterStatus::Pending) ||
            WaitFor(device, [&] { return rhi::GetStatus(device, ticket); }) == false ||
            rhi::CopyReadback(device, ticket, row.GetData(), pitch) != RasterStatus::Ready ||
            rhi::Release(device, ticket) != RasterStatus::Ready ||
            std::fwrite(row.GetData(), 1, pitch, stdout) != pitch)
        {
            return false;
        }
    }
    return inoutRenderer.Release(lease) == RasterStatus::Ready;
}

bool RecordTiming(rhi::DeviceHandle device,
                  uint32 index,
                  const rr::ViewReport& report,
                  uint64 interval,
                  RasterStatus armed) noexcept
{
    if (index >= WARM_FRAMES)
    {
        rhi::GpuTiming sample;
        const RasterStatus queried = rhi::GetGpuTiming(device, sample);
        const bool hasSample = armed == RasterStatus::Ready && queried == RasterStatus::Ready &&
                               sample.State == rhi::GpuTimingState::Available;
        const uint64 record[]{index - WARM_FRAMES,
                              report.Visible,
                              report.Draws,
                              interval,
                              static_cast<uint64>(sample.State),
                              hasSample == true ? static_cast<uint64>(sample.DurationNanoseconds) : 0,
                              static_cast<uint64>(armed),
                              static_cast<uint64>(queried)};
        if (std::fwrite(record, sizeof(record), 1, stdout) != 1)
        {
            return false;
        }
    }
    return true;
}

// Replay the first-room route without the frozen fixture's per-submission
// completion wait. One tick per submission keeps work identical across sizes.
// Record real counter increments independently of the loop and GPU probe.
struct ReplayTarget
{
    rhi::DeviceHandle Device;
    rhi::SurfaceHandle Surface;
    uint32 Width;
    uint32 Height;
    bool IsTimed;
};

bool RunReplayHold(const ReplayTarget& target,
                   platform::Window& inoutWindow,
                   GameWorld& inoutWorld,
                   FrameRenderer& inoutRenderer,
                   float32 scale) noexcept
{
    constexpr uint32 TURN_TICKS = TARGET_HZ / 2;
    constexpr uint32 STOP_BEGIN = 16 * TARGET_HZ;
    constexpr uint32 STOP_END = 22 * TARGET_HZ;
    constexpr uint32 HOLD_FRAMES = WARM_FRAMES + COUNTED_FRAMES;
    uint64 previous = ft::NowTicks();
    uint64 due = previous;
    rr::ViewReport previousReport;
    uint64 previousInterval = 0;
    RasterStatus previousArm = RasterStatus::NotReady;
    for (uint32 index = 0; index < HOLD_FRAMES; ++index)
    {
        if (inoutWindow.HandleEvent({}) == false || inoutWindow.GetNativeWindowInfo().Width != BASE_WIDTH ||
            inoutWindow.GetNativeWindowInfo().Height != BASE_HEIGHT)
        {
            return false;
        }
        TickInput input;
        if (index < STOP_BEGIN || index >= STOP_END)
        {
            input.Axis.X = (index / TURN_TICKS) % 2 == 0 ? 1.0F : -1.0F;
            input.Pressed = index % TURN_TICKS == 0;
        }
        if (inoutWorld.RunTick(input) != Status::Success)
        {
            return false;
        }
        inoutWorld.ConsumeOutbox();
        RenderFrame frame;
        if (inoutWorld.Extract(0, frame, false, inoutWorld.GetTick()) == false)
        {
            return false;
        }
        frame.Camera.Lens.VerticalSpan *= scale;
        frame.Camera.Lens.MinimumVisibleWidth *= scale;
        rr::ViewReport report;
        if (WaitFor(target.Device, [&] { return inoutRenderer.Update(frame, target.Width, target.Height, &report); }) ==
            false)
        {
            return false;
        }
        // Read the previous frame at the last nonblocking opportunity before
        // rearming the single probe. Preserve a pending result as missing.
        if (index != 0 &&
            RecordTiming(target.Device, index - 1, previousReport, previousInterval, previousArm) == false)
        {
            return false;
        }
        previousReport = report;
        previousArm = rhi::ArmGpuTiming(target.Device);
        rhi::SubmissionToken token;
        if (WaitFor(target.Device, [&] { return inoutRenderer.Present(target.Surface, token); }) == false)
        {
            return false;
        }
        const uint64 returned = ft::NowTicks();
        if (target.IsTimed == true)
        {
            rhi::SurfaceInfo surface;
            if (rhi::GetSurfaceInfo(target.Device, target.Surface, surface) != rhi::DeviceStatus::Ready)
            {
                return false;
            }
            // Same mach_absolute_time domain as the external meter reader.
            const uint64 event[]{clock_gettime_nsec_np(CLOCK_UPTIME_RAW),
                                 surface.PresentedFrames,
                                 inoutWorld.GetTick(),
                                 inoutWorld.GetReplayHash()};
            if (std::fwrite(event, sizeof(event), 1, stderr) != 1)
            {
                return false;
            }
        }
        due += ft::NANOSECONDS_PER_SECOND / TARGET_HZ;
        const uint64 now = ft::NowTicks();
        if (now < due)
        {
            threading::SleepFor({due - now});
        }
        else
        {
            due = now;
        }
        previousInterval = returned - previous;
        previous = returned;
    }
    return RecordTiming(target.Device, HOLD_FRAMES - 1, previousReport, previousInterval, previousArm);
}

bool Run(uint32 width, uint32 height, bool isTimed, bool isReplay)
{
    platform::WindowManager manager;
    core::UniquePtr<platform::Window> window;
    if (manager.Initialize({}) == false ||
        manager.CreateWindow({ .Name = "Ludus Metal budget", .Width = LOGICAL_WIDTH, .Height = LOGICAL_HEIGHT },
                             window) == false)
    {
        return false;
    }
    const platform::NativeWindowInfo native = window->GetNativeWindowInfo();
    rhi::DeviceDescription description;
    description.Required.PortableRaster = true;
    description.EnableGpuTiming = isTimed;
    rhi::DeviceHandle device;
    rhi::SurfaceHandle surface;
    if (rhi::CreateDevice({}, native, description, device, surface) != rhi::DeviceStatus::Ready)
    {
        return false;
    }
    rhi::MeasurementAdapter adapter;
    rhi::DeviceInfo info;
    if (rhi::GetMeasurementAdapter(device, adapter) != RasterStatus::Ready ||
        rhi::GetDeviceInfo(device, info) != rhi::DeviceStatus::Ready ||
        info.Startup.SelectedBackend != rhi::Backend::Metal)
    {
        return false;
    }
    std::fputs(adapter.Name, stderr);
    std::fputs("\n", stderr);
    if (native.Width != BASE_WIDTH || native.Height != BASE_HEIGHT)
    {
        std::fputs("Use a 2x Retina display for the 480 x 320 point pilot window.\n", stderr);
        return false;
    }
    FrameRenderer renderer;
    Session session;
    if (session.RequestLoad(ExampleLevel()).Error != LevelError::None)
    {
        return false;
    }
    while (session.GetLoadStage() != LoadStage::Ready)
    {
        if (session.PollLoad() != Status::Success)
        {
            return false;
        }
    }
    RenderFrame frame;
    if (session.Activate() == false || session.World().Extract(0, frame, false, 1) == false ||
        WaitFor(device, [&] { return renderer.Prepare(device); }) == false ||
        rhi::SetFrameTarget(device, surface, { .Width = width, .Height = height }) != rhi::DeviceStatus::Ready)
    {
        return false;
    }
    const gameplay::camera::CameraLens original = frame.Camera.Lens;
    for (const float32 scale : CAMERA_SCALES)
    {
        if (isReplay == true)
        {
            const ReplayTarget target{device, surface, width, height, isTimed};
            if (RunReplayHold(target, *window, session.World(), renderer, scale) == false ||
                SaveImage(renderer, device) == false)
            {
                return false;
            }
            continue;
        }
        frame.Camera.Lens.VerticalSpan = original.VerticalSpan * scale;
        frame.Camera.Lens.MinimumVisibleWidth = original.MinimumVisibleWidth * scale;
        rr::ViewReport report;
        if (WaitFor(device, [&] { return renderer.Update(frame, width, height, &report); }) == false)
        {
            return false;
        }
        uint64 previous = ft::NowTicks();
        uint64 due = previous;
        for (uint32 index = 0; index < WARM_FRAMES + COUNTED_FRAMES; ++index)
        {
            if (window->HandleEvent({}) == false || window->GetNativeWindowInfo().Width != native.Width ||
                window->GetNativeWindowInfo().Height != native.Height)
            {
                return false;
            }
            const RasterStatus armed = rhi::ArmGpuTiming(device);
            rhi::SubmissionToken token;
            if (WaitFor(device, [&] { return renderer.Present(surface, token); }) == false)
            {
                return false;
            }
            const uint64 returned = ft::NowTicks();
            if (WaitFor(device, [&] { return rhi::GetStatus(device, token); }) == false)
            {
                return false;
            }
            if (RecordTiming(device, index, report, returned - previous, armed) == false)
            {
                return false;
            }
            previous = returned;
            due += ft::NANOSECONDS_PER_SECOND / TARGET_HZ;
            const uint64 now = ft::NowTicks();
            if (now < due)
            {
                threading::SleepFor({due - now});
            }
            else
            {
                due = now;
            }
        }
        if (SaveImage(renderer, device) == false)
        {
            return false;
        }
    }
    renderer.Reset();
    return rhi::DestroyDevice(device) == rhi::DeviceStatus::Ready;
}
} // namespace

int main(int argumentCount, char** arguments)
{
    if (argumentCount == 2 && std::string_view(arguments[1]) == "--version")
    {
        std::puts("MetalBudget 0.1.0");
        return 0;
    }
    if (argumentCount != 3)
    {
        std::fputs("Expected full, medium or half followed by timed, disabled, replay or control.\n", stderr);
        return 1;
    }
    const std::string_view extent(arguments[1]);
    const std::string_view timer(arguments[2]);
    constexpr uint32 MEDIUM_WIDTH = 720;
    constexpr uint32 MEDIUM_HEIGHT = 480;
    const bool isReplay = timer == "replay" || timer == "control";
    if ((extent != "full" && extent != "half" && extent != "medium") ||
        (timer != "timed" && timer != "disabled" && isReplay == false))
    {
        return 1;
    }
    const uint32 width = extent == "full" ? BASE_WIDTH : (extent == "half" ? LOGICAL_WIDTH : MEDIUM_WIDTH);
    const uint32 height = extent == "full" ? BASE_HEIGHT : (extent == "half" ? LOGICAL_HEIGHT : MEDIUM_HEIGHT);
    const bool isComplete = Run(width, height, timer == "timed" || timer == "replay", isReplay);
    rhi::Shutdown();
    if (isComplete == false)
    {
        std::fputs(
            "Capture failed. Verify a visible Retina window, Metal device, available storage and matching SDK.\n",
            stderr);
    }
    return isComplete == true ? 0 : 1;
}
