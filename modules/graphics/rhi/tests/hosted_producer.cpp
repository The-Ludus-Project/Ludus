// Game side of the two-process hosted surface tests (hosted_surface_tests.mm on
// macOS, hosted_surface_vulkan_tests.cpp on Linux). It is an ordinary Ludus
// application: with LUDUS_HOSTED_WINDOW set, WindowManager opens a hosted
// window and CreateDevice renders into the hosted surface. Every frame clears to
// HOSTED_TEST_COLOR at the window's current extent until the editor closes the
// window. It then writes its frame statistics (ProducerStatistics) to standard
// output.
//
// Usage: ludus_rhi_hosted_producer [render|pointer|record|capture|forged]
//   render  Render frames as described above.
//   pointer  Render and report relative motion sampled while W is held.
//   record  Render as above with GPU timing enabled, inside one named surface pass
//           (HOSTED_TEST_PASS_NAME), and answer the editor's recording requests with
//           a HostedGpuRecorder (the hosted recording acceptance).
//   capture Render as above and answer the editor's capture requests with a
//           HostedGraphicsCapture, writing under LUDUS_HOSTED_CAPTURE_DIRECTORY (the
//           hosted capture acceptance; Metal needs MTL_CAPTURE_ENABLED=1).
//   forged  Publish one generation whose adapter UUIDs and handles belong to no
//           real image, so the consumer must refuse it, then wait for the close.

#include <ludus/foundation/base/core.h>
#include <ludus/foundation/base/pointer.hpp>

#include <ludus/foundation/time/time.hpp>
#include <ludus/graphics/rhi/device.h>
#include <ludus/graphics/rhi/gpu_scope.h>
#include <ludus/graphics/rhi/graph.h>
#include <ludus/graphics/rhi/hosted_capture.h>
#include <ludus/graphics/rhi/hosted_recorder.h>
#include <ludus/graphics/rhi/raster.h>
#include <ludus/graphics/rhi/rhi.h>
#include <ludus/input/keyboard_event.h>
#include <ludus/platform/base/window.h>
#include <ludus/platform/hosted_surface.h>
#include <ludus/platform/keyboard_sink.h>
#include <ludus/platform/native_window.h>

#include "hosted_test_protocol.h"

#include <cstdlib>
#include <string_view>
#if LUDUS_TARGET_OS == LUDUS_OS_WINDOWS
#    include <windows.h>
#    undef CreateWindow
#else
#    include <unistd.h>
#endif

using namespace ludus::foundation;
namespace rhi = ludus::graphics::rhi;
namespace platform = ludus::platform;
namespace input = ludus::input;
namespace hosted_test = ludus::graphics::rhi::hosted_test;

namespace
{
constexpr int32 EXIT_WINDOW = 2;
constexpr int32 EXIT_DEVICE = 3;
constexpr int32 EXIT_FRAME = 4;
constexpr int32 EXIT_STATISTICS = 5;
constexpr uint64 NANOSECONDS_PER_SECOND = 1'000'000'000;
constexpr uint64 RUN_DEADLINE_NANOSECONDS = 60 * NANOSECONDS_PER_SECOND;
#if LUDUS_TARGET_OS != LUDUS_OS_WINDOWS
constexpr uint32 IDLE_MICROSECONDS = 500;
#endif

void WaitForNextFrame() noexcept
{
#if LUDUS_TARGET_OS == LUDUS_OS_WINDOWS
    ::Sleep(1);
#else
    static_cast<void>(::usleep(IDLE_MICROSECONDS));
#endif
}

bool WriteStatistics(const hosted_test::ProducerStatistics& statistics)
{
#if LUDUS_TARGET_OS == LUDUS_OS_WINDOWS
    DWORD written = 0;
    return ::WriteFile(::GetStdHandle(STD_OUTPUT_HANDLE), &statistics, sizeof(statistics), &written, nullptr) !=
               FALSE &&
           written == sizeof(statistics);
#else
    return ::write(STDOUT_FILENO, &statistics, sizeof(statistics)) == static_cast<ssize_t>(sizeof(statistics));
#endif
}

int32 RunForged(platform::Window& inoutWindow)
{
    platform::HostedSurfaceChannel* channelOrNull = inoutWindow.GetNativeWindowInfo().HostedSurfaceOrNull;
    if (channelOrNull == nullptr)
    {
        return EXIT_WINDOW;
    }
    platform::HostedSurfaceImages images;
    images.Generation = 1;
    images.Width = hosted_test::INITIAL_WIDTH;
    images.Height = hosted_test::INITIAL_HEIGHT;
    for (usize i = 0; i < images.Handles.GetSize(); ++i)
    {
        // Ordinary open files stand in for exported memory of another adapter.
#if LUDUS_TARGET_OS == LUDUS_OS_WINDOWS
        images.Handles[i] =
            platform::HostedImageHandle::FromWin32Handle(::CreateEventW(nullptr, FALSE, FALSE, nullptr));
#else
        images.Handles[i] = platform::HostedImageHandle::FromFileDescriptor(::dup(STDERR_FILENO));
#endif
        images.AllocationSizes[i] = hosted_test::FORGED_ALLOCATION_BYTES;
    }
    images.DeviceUuid.Fill(hosted_test::FORGED_UUID_BYTE);
    images.DriverUuid.Fill(hosted_test::FORGED_UUID_BYTE);
    const time::Timestamp start = time::Now();
    platform::HostedSurfaceStatus status = platform::HostedSurfaceStatus::Busy;
    while (status == platform::HostedSurfaceStatus::Busy &&
           time::Now().Nanoseconds - start.Nanoseconds < RUN_DEADLINE_NANOSECONDS)
    {
        status = channelOrNull->PublishImages(images);
        WaitForNextFrame();
    }
    if (status != platform::HostedSurfaceStatus::Ok)
    {
        return EXIT_FRAME;
    }
    while (inoutWindow.HandleEvent({}) == true &&
           time::Now().Nanoseconds - start.Nanoseconds < RUN_DEADLINE_NANOSECONDS)
    {
        WaitForNextFrame();
    }
    return WriteStatistics({}) == true ? 0 : EXIT_STATISTICS;
}

/// Encode the recorded frame's one named pass: clear the acquired surface to the test colour.
/// The scope stays open until EndFrame submits the frame, which closes it.
void EncodeRecordedPass(rhi::DeviceHandle device, const rhi::GpuScopeDescription& scope)
{
    // Annotation statuses never fail rendering; an unnamed pass is counted, not sampled.
    static_cast<void>(rhi::BeginGpuScope(device, scope));
    rhi::RasterPassDescription pass;
    for (usize i = 0; i < hosted_test::HOSTED_TEST_COLOR.GetSize(); ++i)
    {
        pass.Clear[i] = static_cast<float32>(hosted_test::HOSTED_TEST_COLOR[i]);
    }
    // A pass that cannot be encoded leaves the frame's own clear, in the same colour.
    static_cast<void>(rhi::BeginRasterPass(device, pass));
}

struct MovementProbe final
{
    hosted_test::ProducerStatistics& Statistics;
    bool HasChanged = false;

    [[nodiscard]] platform::KeyboardSink GetSink() noexcept
    {
        return
        {
            .OnRecord =
                [](void* context, const input::KeyboardRecord& record) noexcept {
                    MovementProbe& probe = *static_cast<MovementProbe*>(context);
                    if (record.PhysicalKey == input::Key::KeyW)
                    {
                        probe.Statistics.IsMovementHeld = record.Transition == input::KeyTransition::Down;
                        probe.HasChanged = true;
                    }
                },
            .OnReset =
                [](void* context, input::ResetReason reason, const input::FocusBaseline& baseline) noexcept {
                    MovementProbe& probe = *static_cast<MovementProbe*>(context);
                    if (reason == input::ResetReason::FocusLost && probe.Statistics.IsMovementHeld == true)
                    {
                        ++probe.Statistics.HeldMovementFocusLosses;
                    }
                    probe.Statistics.IsMovementHeld = baseline.Keys[input::KeyIndex(input::Key::KeyW)];
                    probe.HasChanged = true;
                },
            .UserData = this,
        };
    }
};

int32 RunRender(platform::Window& inoutWindow, bool shouldRecord, bool shouldCapture, bool shouldProbePointer)
{
    rhi::DeviceHandle device;
    rhi::SurfaceHandle surface;
    rhi::ApplicationInfo application;
    application.Name = hosted_test::HOSTED_TEST_PRODUCER_NAME.data();
    rhi::DeviceDescription description;
    description.EnableGpuTiming = shouldRecord;
    if (rhi::CreateDevice(application, inoutWindow.GetNativeWindowInfo(), description, device, surface) !=
        rhi::DeviceStatus::Ready)
    {
        return EXIT_DEVICE;
    }
    rhi::HostedGpuRecorder recorder;
    rhi::GpuScopeDescription scope;
    if (shouldRecord == true &&
        (recorder.Attach(
             inoutWindow.GetNativeWindowInfo(),
             {hosted_test::HOSTED_TEST_PRODUCER_NAME.data(), hosted_test::HOSTED_TEST_PRODUCER_NAME.size()}) == false ||
         rhi::MakeGpuScope(hosted_test::HOSTED_TEST_PASS_IDENTITY,
                           {hosted_test::HOSTED_TEST_PASS_NAME.data(), hosted_test::HOSTED_TEST_PASS_NAME.size()},
                           scope) == false))
    {
        static_cast<void>(rhi::DestroyDevice(device));
        return EXIT_DEVICE;
    }
    rhi::HostedGraphicsCapture capture;
    if (shouldCapture == true &&
        (capture.Attach(
             inoutWindow.GetNativeWindowInfo(),
             {hosted_test::HOSTED_TEST_PRODUCER_NAME.data(), hosted_test::HOSTED_TEST_PRODUCER_NAME.size()}) == false ||
         capture.SetWorld({hosted_test::HOSTED_TEST_WORLD.data(), hosted_test::HOSTED_TEST_WORLD.size()}) == false))
    {
        static_cast<void>(rhi::DestroyDevice(device));
        return EXIT_DEVICE;
    }
    hosted_test::ProducerStatistics statistics;
    MovementProbe movement{statistics};
    if (shouldProbePointer == true)
    {
        inoutWindow.AttachKeyboardSink(movement.GetSink());
    }
    int32 exitCode = 0;
    const time::Timestamp start = time::Now();
    while (inoutWindow.HandleEvent({}) == true &&
           time::Now().Nanoseconds - start.Nanoseconds < RUN_DEADLINE_NANOSECONDS)
    {
        if (shouldProbePointer == true)
        {
            const input::RelativePointerMotion motion = inoutWindow.TakeRelativePointerMotion();
            if (statistics.IsMovementHeld == true && (motion.Horizontal != 0 || motion.Vertical != 0))
            {
                statistics.HorizontalLookWhileMoving += motion.Horizontal;
                statistics.VerticalLookWhileMoving += motion.Vertical;
                movement.HasChanged = true;
            }
            if (movement.HasChanged == true)
            {
                movement.HasChanged = false;
                if (WriteStatistics(statistics) == false)
                {
                    exitCode = EXIT_STATISTICS;
                    break;
                }
            }
        }
        const platform::NativeWindowInfo info = inoutWindow.GetNativeWindowInfo();
        rhi::FrameTarget target;
        target.Width = info.Width;
        target.Height = info.Height;
        target.Red = hosted_test::HOSTED_TEST_COLOR[0];
        target.Green = hosted_test::HOSTED_TEST_COLOR[1];
        target.Blue = hosted_test::HOSTED_TEST_COLOR[2];
        target.Alpha = hosted_test::HOSTED_TEST_COLOR[3];
        if (rhi::SetFrameTarget(device, surface, target) != rhi::DeviceStatus::Ready)
        {
            exitCode = EXIT_FRAME;
            break;
        }
        recorder.BeginFrame(device);
        capture.BeginFrame(device);
        const time::Timestamp before = time::Now();
        const rhi::DeviceStatus status = rhi::BeginFrame(device, surface);
        const uint64 elapsed = time::Now().Nanoseconds - before.Nanoseconds;
        if (status == rhi::DeviceStatus::Ready)
        {
            if (shouldRecord == true)
            {
                EncodeRecordedPass(device, scope);
            }
            if (rhi::EndFrame(device) != rhi::DeviceStatus::Ready)
            {
                recorder.EndFrame(false);
                exitCode = EXIT_FRAME;
                break;
            }
            recorder.EndFrame(true);
            capture.EndFrame();
            ++statistics.ReadyFrames;
            statistics.LastRenderedScale = info.Scale;
        }
        else if (status == rhi::DeviceStatus::Skipped)
        {
            recorder.EndFrame(false);
            capture.EndFrame();
            ++statistics.SkippedFrames;
            statistics.MaxSkippedNanoseconds =
                elapsed > statistics.MaxSkippedNanoseconds ? elapsed : statistics.MaxSkippedNanoseconds;
        }
        else
        {
            exitCode = EXIT_FRAME;
            break;
        }
        WaitForNextFrame();
    }
    if (shouldProbePointer == true)
    {
        inoutWindow.DetachKeyboardSink();
    }
    recorder.Detach();
    capture.Detach();
    static_cast<void>(rhi::DestroyDevice(device));
    if (WriteStatistics(statistics) == false)
    {
        return EXIT_STATISTICS;
    }
    return exitCode;
}
} // namespace

int main(int argumentCount, char** arguments)
{
    const std::string_view mode = argumentCount > 1 ? std::string_view(arguments[1]) : std::string_view("render");
    platform::WindowManager manager;
    UniquePtr<platform::Window> window;
    platform::Window::CreateInfo info;
    info.Name = "hosted producer";
    info.ShouldReceiveHostedRelativePointer = mode == "pointer";
    if (manager.Initialize({}) == false || manager.CreateWindow(info, window) == false ||
        window->GetNativeWindowInfo().System != platform::WindowSystem::Hosted)
    {
        return EXIT_WINDOW;
    }
    if (mode == "forged")
    {
        return RunForged(*window);
    }
    return RunRender(*window, mode == "record", mode == "capture", info.ShouldReceiveHostedRelativePointer);
}
