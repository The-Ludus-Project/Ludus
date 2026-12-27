#include <ludus/foundation/base/pointer.hpp>
#include <ludus/foundation/base/types.h>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/graphics/rhi/adapter.h>
#include <ludus/graphics/rhi/device.h>
#include <ludus/graphics/rhi/gpu_scope.h>
#include <ludus/graphics/rhi/graph.h>
#include <ludus/graphics/rhi/graphics_capture.h>
#include <ludus/graphics/rhi/lifetime.h>
#include <ludus/graphics/rhi/measurement.h>
#include <ludus/graphics/rhi/native_interop.h>
#include <ludus/graphics/rhi/render.h>
#include <ludus/graphics/rhi/rhi.h>
#include <ludus/platform/base/window.h>
#include <ludus/platform/native_window.h>

#include "internal/metal_compile_options.h"
#include "internal/metal_compile_retry.h"
#include "internal/readback.h"

#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <string_view>

#import <AppKit/AppKit.h>
#import <Metal/Metal.h>
#import <QuartzCore/CAMetalLayer.h>
#import <QuartzCore/CATransaction.h>

#include <catch2/catch_test_macros.hpp>

using namespace ludus::foundation;
namespace rhi = ludus::graphics::rhi;
namespace
{
struct Guard final
{
    Guard() noexcept
    {
        rhi::Shutdown();
    }
    ~Guard() noexcept
    {
        rhi::Shutdown();
    }
};
constexpr std::string_view MSL = R"MSL(
#include <metal_stdlib>
using namespace metal;
vertex float4 vertexMain(uint index [[vertex_id]]) {
    float2 p = index == 0 ? float2(-1,-1) : index == 1 ? float2(3,-1) : float2(-1,3);
    return float4(p,0,1);
}
fragment float4 fragmentMain(constant float4& color [[buffer(0)]]) { return color; }
fragment float4 badBinding(constant float4& color [[buffer(1)]]) { return color; }
fragment float4 greenMain() { return float4(0,1,0,1); }
)MSL";
void RequireDevice()
{
    if (rhi::Start({}, { .Width = 17, .Height = 9 }) != rhi::StartStatus::Ready)
    {
        REQUIRE(rhi::GetStartup().Error == rhi::StartupError::AdapterUnavailable);
        SKIP("No Metal adapter on this host");
    }
}
rhi::ShaderDescription Description(rhi::ShaderStage stage, std::string_view entry, usize size = 0)
{
    rhi::ShaderDescription result;
    result.Stage = stage;
    result.UniformSize = size;
    result.Msl = MSL;
    result.MslEntry = entry;
    return result;
}
} // namespace

TEST_CASE("Metal validates the native startup policy before device acquisition", "[rhi][macos]")
{
    Guard guard;
    CHECK(rhi::Start({}, {}, rhi::BackendSelection::WebGPU) == rhi::StartStatus::Failed);
    CHECK(rhi::GetStartup().Error == rhi::StartupError::BackendUnavailable);
    rhi::Shutdown();
    rhi::WindowInfo invalid;
    invalid.System = ludus::platform::WindowSystem::Cocoa;
    CHECK(rhi::Start({}, invalid) == rhi::StartStatus::Failed);
    CHECK(rhi::GetStartup().Error == rhi::StartupError::InvalidWindow);
    CHECK(rhi::Start({}, {}) == rhi::StartStatus::Busy);
}
TEST_CASE("Metal clears a headless target and restarts after shutdown", "[rhi][macos][gpu]")
{
    Guard guard;
    RequireDevice();
    CHECK(rhi::GetStartup().SelectedBackend == rhi::Backend::Metal);
    REQUIRE(rhi::SetFrameTarget({ .Width = 17, .Height = 9, .Red = 0.25, .Green = 0.5, .Blue = 0.75, .Alpha = 1 }) ==
            rhi::FrameStatus::Ready);
    REQUIRE(rhi::BeginFrameStatus() == rhi::FrameStatus::Ready);
    CHECK(rhi::GetFrameInfo().Width == 17);
    CHECK(rhi::GetFrameInfo().Encoding == rhi::SurfaceEncoding::Unorm);
    REQUIRE(rhi::EndFrameStatus() == rhi::FrameStatus::Ready);
    uint8 pixels[17 * 9 * 4]{};
    REQUIRE(rhi::backend::ReadHeadlessPixels(pixels));
    for (usize i = 0; i < sizeof(pixels); i += 4)
    {
        CHECK(pixels[i] == 64);
        CHECK(pixels[i + 1] == 128);
        CHECK(pixels[i + 2] == 191);
        CHECK(pixels[i + 3] == 255);
    }
    REQUIRE(rhi::SetFrameTarget(
    {
        .Width = 2,
        .Height = 1,
        .ShouldPresentToSurface = false,
    }) == rhi::FrameStatus::Ready);
    REQUIRE(rhi::BeginFrameStatus() == rhi::FrameStatus::Ready);
    REQUIRE(rhi::EndFrameStatus() == rhi::FrameStatus::Ready);
    uint8 preserved[sizeof(pixels)]{};
    REQUIRE(rhi::backend::ReadHeadlessPixels(preserved));
    CHECK(std::memcmp(pixels, preserved, sizeof(pixels)) == 0);
    CHECK(rhi::SetFrameTarget({ .Width = 0, .Height = 9 }) == rhi::FrameStatus::Ready);
    CHECK(rhi::BeginFrameStatus() == rhi::FrameStatus::Skipped);
    CHECK(rhi::SetFrameTarget({ .Width = 17, .Height = 9, .Red = -1 }) == rhi::FrameStatus::Failed);
    rhi::Shutdown();
    REQUIRE(rhi::Start({}, { .Width = 17, .Height = 9 }) == rhi::StartStatus::Ready);
    REQUIRE(rhi::GetStartup().State == rhi::StartupState::Ready);
    REQUIRE(rhi::BeginFrameStatus() == rhi::FrameStatus::Ready);
    REQUIRE(rhi::EndFrameStatus() == rhi::FrameStatus::Ready);
    rhi::Shutdown();
    REQUIRE(rhi::Start({}, { .Width = 17, .Height = 9 }) == rhi::StartStatus::Ready);
    REQUIRE(rhi::BeginFrameStatus() == rhi::FrameStatus::Ready);
    // Abort an unsubmitted encoder.
    rhi::Shutdown();
    REQUIRE(rhi::Start({}, {}) == rhi::StartStatus::Ready);
}
TEST_CASE("Metal verifies compiled stages and actual pipeline bindings", "[rhi][macos][gpu]")
{
    Guard guard;
    RequireDevice();
    rhi::ShaderHandle vertex, fragment, invalid;
    rhi::UniformHandle uniform;
    rhi::PipelineHandle pipeline;
    REQUIRE(rhi::CreateShader(Description(rhi::ShaderStage::Vertex, "vertexMain"), vertex) ==
            rhi::ResourceStatus::Ready);
    auto bad = Description(rhi::ShaderStage::Vertex, "fragmentMain");
    REQUIRE(rhi::CreateShader(bad, invalid) == rhi::ResourceStatus::Failed);
    REQUIRE(rhi::Destroy(invalid) == rhi::ResourceStatus::Ready);
    invalid = {};
    bad.Msl = "invalid shader";
    REQUIRE(rhi::CreateShader(bad, invalid) == rhi::ResourceStatus::Failed);
    REQUIRE(rhi::Destroy(invalid) == rhi::ResourceStatus::Ready);
    invalid = {};
    REQUIRE(rhi::CreateUniform(16, uniform) == rhi::ResourceStatus::Ready);
    REQUIRE(rhi::CreateShader(Description(rhi::ShaderStage::Fragment, "badBinding", 16), fragment) ==
            rhi::ResourceStatus::Ready);
    REQUIRE(rhi::CreatePipeline({vertex, fragment, uniform}, pipeline) == rhi::ResourceStatus::Failed);
    REQUIRE(rhi::Destroy(pipeline) == rhi::ResourceStatus::Ready);
    pipeline = {};
    REQUIRE(rhi::Destroy(fragment) == rhi::ResourceStatus::Ready);
    fragment = {};
    // Under-reporting occupied bytes must fail even though the allocated buffer fits.
    REQUIRE(rhi::CreateShader(Description(rhi::ShaderStage::Fragment, "fragmentMain", 0), fragment) ==
            rhi::ResourceStatus::Ready);
    REQUIRE(rhi::CreatePipeline({vertex, fragment, uniform}, pipeline) == rhi::ResourceStatus::Failed);
    REQUIRE(rhi::Destroy(pipeline) == rhi::ResourceStatus::Ready);
    pipeline = {};
    REQUIRE(rhi::Destroy(fragment) == rhi::ResourceStatus::Ready);
    fragment = {};
    REQUIRE(rhi::CreateShader(Description(rhi::ShaderStage::Fragment, "fragmentMain", 16), fragment) ==
            rhi::ResourceStatus::Ready);
    REQUIRE(rhi::CreatePipeline({vertex, fragment, uniform}, pipeline) == rhi::ResourceStatus::Ready);
    CHECK(rhi::Destroy(uniform) == rhi::ResourceStatus::InUse);
    const float32 color[] = {0.25F, 0.5F, 0.75F, 1};
    const ludus::foundation::BorrowedView<const uint8> bytes(reinterpret_cast<const uint8*>(color), sizeof(color));
    REQUIRE(rhi::BeginFrameStatus() == rhi::FrameStatus::Ready);
    CHECK(rhi::DrawFullscreen(pipeline) == rhi::ResourceStatus::InvalidState);
    REQUIRE(rhi::UpdateUniform(uniform, bytes) == rhi::ResourceStatus::Ready);
    REQUIRE(rhi::DrawFullscreen(pipeline) == rhi::ResourceStatus::Ready);
    CHECK(rhi::DrawFullscreen(pipeline) == rhi::ResourceStatus::InvalidState);
    REQUIRE(rhi::EndFrameStatus() == rhi::FrameStatus::Ready);
    // Submitted buffers retain resources until completion, even after handles die.
    REQUIRE(rhi::Destroy(pipeline) == rhi::ResourceStatus::Ready);
    REQUIRE(rhi::Destroy(uniform) == rhi::ResourceStatus::Ready);
    REQUIRE(rhi::Destroy(vertex) == rhi::ResourceStatus::Ready);
    REQUIRE(rhi::Destroy(fragment) == rhi::ResourceStatus::Ready);
    uint8 pixels[17 * 9 * 4]{};
    REQUIRE(rhi::backend::ReadHeadlessPixels(pixels));
    CHECK(pixels[0] == 64);
    CHECK(pixels[1] == 128);
    CHECK(pixels[2] == 191);
    CHECK(pixels[3] == 255);
    rhi::Shutdown();
    CHECK(rhi::GetStatus(pipeline) == rhi::ResourceStatus::InvalidHandle);
}
TEST_CASE("Metal presents through a borrowed Cocoa view and restores its layer", "[rhi][macos][cocoa][gpu]")
{
    if (std::getenv("LUDUS_TEST_COCOA") == nullptr)
    {
        SKIP("Set LUDUS_TEST_COCOA=1 with a WindowServer session");
    }
    @autoreleasepool
    {
        Guard guard;
        RequireDevice();
        rhi::Shutdown();
        using namespace ludus::platform;
        WindowManager manager;
        REQUIRE(manager.Initialize({}));
        UniquePtr<Window> window;
        REQUIRE(manager.CreateWindow({ .Name = "Metal RHI test", .Width = 160, .Height = 120 }, window));
        // Destroy the connection before the borrowed view on assertion failure.
        Guard connectionGuard;
        const auto native = window->GetNativeWindowInfo();
        NSView* view = (__bridge NSView*)native.CocoaView;
        const BOOL wantsLayer = view.wantsLayer;
        CALayer* previous = view.layer;
        REQUIRE(rhi::Start({}, native) == rhi::StartStatus::Ready);
        CHECK([view.layer isKindOfClass:[CAMetalLayer class]]);
        REQUIRE(rhi::SetFrameTarget({ .Width = native.Width, .Height = native.Height, .Green = 0.5, .Alpha = 1 }) ==
                rhi::FrameStatus::Ready);
        REQUIRE(rhi::BeginFrameStatus() == rhi::FrameStatus::Ready);
        CHECK(rhi::GetFrameInfo().Width == native.Width);
        REQUIRE(rhi::EndFrameStatus() == rhi::FrameStatus::Ready);
        rhi::Shutdown();
        CHECK(view.wantsLayer == wantsLayer);
        CHECK(view.layer == previous);
    }
}

namespace
{
struct OffscreenFrameProbe final
{
    static constexpr uint64 FIRST_GATE = 1;
    static constexpr uint64 SECOND_GATE = 2;

    rhi::NativeDeviceLease Lease;
    id<MTLSharedEvent> GateOrNull = nil;
    id<MTLCommandBuffer> FirstOrNull = nil;
    id<MTLCommandBuffer> SecondOrNull = nil;
    id<MTLCommandBuffer> PresentedCommandOrNull = nil;
    id<CAMetalDrawable> DrawableOrNull = nil;
    id<CAMetalDrawable> ScheduledDrawableOrNull = nil;
    usize AcquireCalls = 0;
    usize PresentCalls = 0;
    bool HasWaitedForPendingFirst = false;
    bool HasCompletedFirstAtAcquire = false;

    ~OffscreenFrameProbe() noexcept
    {
        GateOrNull.signaledValue = SECOND_GATE;
        rhi::backend::SetMetalFrameObserver(nullptr, nullptr);
        static_cast<void>(rhi::ReleaseNativeDevice(Lease));
    }

    void Install(rhi::DeviceHandle device)
    {
        REQUIRE(rhi::AcquireNativeDevice(device, Lease) == rhi::RasterStatus::Ready);
        rhi::NativeDeviceInfo native;
        REQUIRE(rhi::GetNativeDeviceInfo(Lease, native) == rhi::RasterStatus::Ready);
        id<MTLDevice> metal = (__bridge id<MTLDevice>)native.Identity.Device.GetObject();
        GateOrNull = [metal newSharedEvent];
        REQUIRE(GateOrNull != nil);
        rhi::backend::SetMetalFrameObserver(Observe, this);
    }

    static void Observe(void* contextOrNull, rhi::backend::MetalFrameEvent event, void* objectOrNull) noexcept
    {
        OffscreenFrameProbe& probe = *static_cast<OffscreenFrameProbe*>(contextOrNull);
        using rhi::backend::MetalFrameEvent;
        switch (event)
        {
            case MetalFrameEvent::WaitForSlot: {
                id<MTLCommandBuffer> commandOrNull = (__bridge id<MTLCommandBuffer>)objectOrNull;
                if (commandOrNull != nil)
                {
                    probe.HasWaitedForPendingFirst =
                        commandOrNull == probe.FirstOrNull && commandOrNull.status < MTLCommandBufferStatusCompleted;
                    // Release only the first job at slot reuse. Release both on an unexpected wait
                    // so the failed assertion can finish without blocking teardown.
                    probe.GateOrNull.signaledValue = commandOrNull == probe.FirstOrNull ? FIRST_GATE : SECOND_GATE;
                }
                break;
            }
            case MetalFrameEvent::AcquireDrawable:
                ++probe.AcquireCalls;
                probe.DrawableOrNull = (__bridge id<CAMetalDrawable>)objectOrNull;
                probe.HasCompletedFirstAtAcquire = probe.FirstOrNull.status == MTLCommandBufferStatusCompleted;
                break;
            case MetalFrameEvent::PresentDrawable:
                ++probe.PresentCalls;
                probe.ScheduledDrawableOrNull = (__bridge id<CAMetalDrawable>)objectOrNull;
                break;
            case MetalFrameEvent::OpenCommand: {
                id<MTLCommandBuffer> command = (__bridge id<MTLCommandBuffer>)objectOrNull;
                // A CPU signal releases actual GPU work in each Metal command buffer.
                // https://developer.apple.com/documentation/metal/synchronizing-events-between-a-gpu-and-the-cpu
                if (probe.FirstOrNull == nil)
                {
                    probe.FirstOrNull = command;
                    [command encodeWaitForEvent:probe.GateOrNull value:FIRST_GATE];
                }
                else if (probe.SecondOrNull == nil)
                {
                    probe.SecondOrNull = command;
                    [command encodeWaitForEvent:probe.GateOrNull value:SECOND_GATE];
                }
                else
                {
                    probe.PresentedCommandOrNull = command;
                }
                break;
            }
        }
    }
};
} // namespace

TEST_CASE("Metal offscreen frames reuse Cocoa frame slots before presentation resumes",
          "[rhi][macos][cocoa][gpu][offscreen]")
{
    if (std::getenv("LUDUS_TEST_COCOA") == nullptr)
    {
        SKIP("Set LUDUS_TEST_COCOA=1 with a WindowServer session");
    }
    @autoreleasepool
    {
        Guard guard;
        RequireDevice();
        rhi::Shutdown();
        ludus::platform::WindowManager manager;
        REQUIRE(manager.Initialize({}));
        UniquePtr<ludus::platform::Window> window;
        REQUIRE(manager.CreateWindow({ .Name = "Metal offscreen frame slots", .Width = 160, .Height = 120 }, window));
        Guard connectionGuard;
        const ludus::platform::NativeWindowInfo native = window->GetNativeWindowInfo();
        NSWindow* nativeWindow = (__bridge NSWindow*)native.CocoaWindow;
        // Make the temporary surface visible even when the active Space has a fullscreen window.
        nativeWindow.level = NSFloatingWindowLevel;
        nativeWindow.collectionBehavior =
            NSWindowCollectionBehaviorCanJoinAllSpaces | NSWindowCollectionBehaviorFullScreenAuxiliary;
        rhi::DeviceHandle device;
        rhi::SurfaceHandle surface;
        REQUIRE(rhi::CreateDevice({}, native, {}, device, surface) == rhi::DeviceStatus::Ready);
        OffscreenFrameProbe probe;
        probe.Install(device);

        [nativeWindow orderOut:nil];
        REQUIRE(nativeWindow.visible == NO);
        REQUIRE(rhi::BeginFrame(device, surface) == rhi::DeviceStatus::Skipped);
        REQUIRE(rhi::SetFrameTarget(device, surface, { .ShouldPresentToSurface = false }) == rhi::DeviceStatus::Ready);
        REQUIRE(rhi::BeginFrame(device, surface) == rhi::DeviceStatus::Skipped);
        const rhi::FrameTarget offscreen{ .Width = 2, .Height = 1, .ShouldPresentToSurface = false };
        REQUIRE(rhi::SetFrameTarget(device, surface, offscreen) == rhi::DeviceStatus::Ready);
        rhi::TextureHandle texture;
        REQUIRE(rhi::CreateTexture(device,
                                   { .Width = offscreen.Width, .Height = offscreen.Height, .Attachment = true },
                                   {},
                                   texture) == rhi::RasterStatus::Ready);
        rhi::SubmissionToken first;
        rhi::SubmissionToken second;
        for (rhi::SubmissionToken* token : {&first, &second})
        {
            REQUIRE(rhi::BeginFrame(device, surface) == rhi::DeviceStatus::Ready);
            rhi::FrameInfo frame;
            REQUIRE(rhi::GetFrameInfo(device, surface, frame) == rhi::DeviceStatus::Ready);
            CHECK(frame.Width == offscreen.Width);
            CHECK(frame.Height == offscreen.Height);
            CHECK(rhi::BeginRasterPass(device, {}) == rhi::RasterStatus::InvalidState);
            rhi::RasterPassDescription pass;
            pass.Color = texture;
            pass.Clear[0] = 1;
            REQUIRE(rhi::BeginRasterPass(device, pass) == rhi::RasterStatus::Ready);
            REQUIRE(rhi::EndFrame(device, *token) == rhi::RasterStatus::Ready);
        }
        CHECK(rhi::GetStatus(device, first) == rhi::RasterStatus::Pending);
        CHECK(rhi::GetStatus(device, second) == rhi::RasterStatus::Pending);
        CHECK(probe.AcquireCalls == 0);
        CHECK(probe.PresentCalls == 0);
        REQUIRE(rhi::Destroy(device, texture) == rhi::RasterStatus::Ready);
        rhi::StorageUsage usage;
        REQUIRE(rhi::GetStorageUsage(device, usage) == rhi::RasterStatus::Ready);
        CHECK(usage.DetachedRecords == 1);
        rhi::SurfaceInfo info;
        REQUIRE(rhi::GetSurfaceInfo(device, surface, info) == rhi::DeviceStatus::Ready);
        CHECK(info.SubmittedFrames == 2);
        CHECK(info.RenderedFrames == 0);
        CHECK(info.PresentedFrames == 0);

        [nativeWindow orderFrontRegardless];
        REQUIRE(window->HandleEvent({}) == true);
        REQUIRE(nativeWindow.visible == YES);
        // The fixture drives AppKit without NSApplication's continuous event loop.
        [CATransaction flush];
        REQUIRE(rhi::SetFrameTarget(device, surface, { .Width = native.Width, .Height = native.Height }) ==
                rhi::DeviceStatus::Ready);
        REQUIRE(rhi::BeginFrame(device, surface) == rhi::DeviceStatus::Ready);
        CHECK(probe.HasWaitedForPendingFirst == true);
        CHECK(probe.HasCompletedFirstAtAcquire == true);
        CHECK(probe.AcquireCalls == 1);
        REQUIRE(probe.DrawableOrNull != nil);
        CHECK(rhi::GetStatus(device, first) == rhi::RasterStatus::Ready);
        CHECK(rhi::GetStatus(device, second) == rhi::RasterStatus::Pending);
        REQUIRE(rhi::GetStorageUsage(device, usage) == rhi::RasterStatus::Ready);
        CHECK(usage.DetachedRecords == 1);
        [CATransaction flush];
        REQUIRE(rhi::EndFrame(device) == rhi::DeviceStatus::Ready);
        CHECK(probe.PresentCalls == 1);
        CHECK(probe.ScheduledDrawableOrNull == probe.DrawableOrNull);
        probe.GateOrNull.signaledValue = OffscreenFrameProbe::SECOND_GATE;
        REQUIRE(probe.PresentedCommandOrNull != nil);
        [probe.PresentedCommandOrNull waitUntilCompleted];
        CHECK(probe.PresentedCommandOrNull.status == MTLCommandBufferStatusCompleted);
        CHECK(rhi::GetStatus(device, second) == rhi::RasterStatus::Ready);
        REQUIRE(rhi::GetStorageUsage(device, usage) == rhi::RasterStatus::Ready);
        CHECK(usage.DetachedRecords == 0);
        REQUIRE(rhi::GetSurfaceInfo(device, surface, info) == rhi::DeviceStatus::Ready);
        CHECK(info.SubmittedFrames == 3);
        CHECK(info.RenderedFrames == 3);
        CHECK(info.PresentedFrames == 1);
    }
}

TEST_CASE("Metal detaches a borrowed Cocoa view before retained device retirement", "[rhi][macos][cocoa][gpu]")
{
    if (std::getenv("LUDUS_TEST_COCOA") == nullptr)
    {
        SKIP("Set LUDUS_TEST_COCOA=1 with a WindowServer session");
    }
    @autoreleasepool
    {
        Guard guard;
        RequireDevice();
        rhi::Shutdown();
        ludus::platform::WindowManager manager;
        REQUIRE(manager.Initialize({}));
        UniquePtr<ludus::platform::Window> window;
        REQUIRE(manager.CreateWindow({ .Name = "Native bridge retirement", .Width = 160, .Height = 120 }, window));
        struct LeaseGuard final
        {
            rhi::NativeDeviceLease Lease;
            ~LeaseGuard() noexcept
            {
                rhi::Shutdown();
                static_cast<void>(rhi::ReleaseNativeDevice(Lease));
            }
        } retained;
        const auto native = window->GetNativeWindowInfo();
        __weak NSView* borrowed = (__bridge NSView*)native.CocoaView;
        const BOOL wantsLayer = borrowed.wantsLayer;
        CALayer* previous = borrowed.layer;
        rhi::DeviceHandle device;
        rhi::SurfaceHandle surface;
        REQUIRE(rhi::CreateDevice({}, native, {}, device, surface) == rhi::DeviceStatus::Ready);
        REQUIRE(rhi::AcquireNativeDevice(device, retained.Lease) == rhi::RasterStatus::Ready);
        REQUIRE(rhi::DestroyDevice(device) == rhi::DeviceStatus::Ready);
        CHECK(borrowed.wantsLayer == wantsLayer);
        CHECK(borrowed.layer == previous);
        window.Reset();
        rhi::NativeDeviceInfo info;
        REQUIRE(rhi::GetNativeDeviceInfo(retained.Lease, info) == rhi::RasterStatus::Ready);
        CHECK(info.Retiring);
        CHECK(info.Identity.Device.IsNull() == false);
        REQUIRE(rhi::ReleaseNativeDevice(retained.Lease) == rhi::RasterStatus::Ready);
        REQUIRE(rhi::Start({}, {}) == rhi::StartStatus::Ready);
    }
}

TEST_CASE("R7 optional Metal probe survives skipped acquisition, resize and pending teardown",
          "[rhi][macos][cocoa][measurement][gpu]")
{
    if (std::getenv("LUDUS_TEST_COCOA") == nullptr)
    {
        SKIP("Set LUDUS_TEST_COCOA=1 with a WindowServer session");
    }
    @autoreleasepool
    {
        Guard guard;
        RequireDevice();
        rhi::Shutdown();
        ludus::platform::WindowManager manager;
        REQUIRE(manager.Initialize({}));
        UniquePtr<ludus::platform::Window> window;
        REQUIRE(manager.CreateWindow({ .Name = "R7 Metal qualification", .Width = 160, .Height = 120 }, window));
        Guard connectionGuard;
        rhi::DeviceHandle device;
        rhi::SurfaceHandle surface;
        rhi::DeviceDescription description;
        description.EnableGpuTiming = true;
        REQUIRE(rhi::CreateDevice({}, window->GetNativeWindowInfo(), description, device, surface) ==
                rhi::DeviceStatus::Ready);
        rhi::MeasurementAdapter adapter;
        REQUIRE(rhi::GetMeasurementAdapter(device, adapter) == rhi::RasterStatus::Ready);
        CHECK(adapter.Name[0] != '\0');
        CHECK(adapter.SoftwareKnown);
        CHECK_FALSE(adapter.Software);
        REQUIRE(rhi::ArmGpuTiming(device) == rhi::RasterStatus::Ready);
        REQUIRE(rhi::SetFrameTarget(device, surface, {}) == rhi::DeviceStatus::Ready);
        REQUIRE(rhi::BeginFrame(device, surface) == rhi::DeviceStatus::Skipped);
        rhi::GpuTiming timing;
        REQUIRE(rhi::GetGpuTiming(device, timing) == rhi::RasterStatus::Ready);
        CHECK(timing.State == rhi::GpuTimingState::Armed);
        for (const uint32 width : {160U, 80U, 96U})
        {
            REQUIRE(rhi::SetFrameTarget(device, surface, { .Width = width, .Height = 64 }) == rhi::DeviceStatus::Ready);
            REQUIRE(rhi::BeginFrame(device, surface) == rhi::DeviceStatus::Ready);
            rhi::FrameInfo frame;
            REQUIRE(rhi::GetFrameInfo(device, surface, frame) == rhi::DeviceStatus::Ready);
            CHECK(frame.Width == width);
            CHECK(frame.Height == 64);
            REQUIRE(rhi::EndFrame(device) == rhi::DeviceStatus::Ready);
            for (uint32 poll = 0; poll < 5000; ++poll)
            {
                REQUIRE(rhi::GetGpuTiming(device, timing) == rhi::RasterStatus::Ready);
                if (timing.State != rhi::GpuTimingState::Pending)
                {
                    break;
                }
                [NSThread sleepForTimeInterval:.001];
            }
            CHECK(timing.State == rhi::GpuTimingState::Available);
            CHECK(timing.DurationNanoseconds >= 0);
            REQUIRE(rhi::ArmGpuTiming(device) == rhi::RasterStatus::Ready);
        }
        REQUIRE(rhi::BeginFrame(device, surface) == rhi::DeviceStatus::Ready);
        REQUIRE(rhi::EndFrame(device) == rhi::DeviceStatus::Ready);
        const auto stale = device;
        REQUIRE(rhi::DestroyDevice(device) == rhi::DeviceStatus::Ready);
        timing.DurationNanoseconds = 123;
        CHECK(rhi::GetGpuTiming(stale, timing) == rhi::RasterStatus::InvalidHandle);
        CHECK(timing.DurationNanoseconds == 123);
        surface = {};
        REQUIRE(rhi::CreateDevice({}, window->GetNativeWindowInfo(), description, device, surface) ==
                rhi::DeviceStatus::Ready);
        REQUIRE(rhi::GetGpuTiming(device, timing) == rhi::RasterStatus::Ready);
        CHECK(timing.State == rhi::GpuTimingState::Empty);
        REQUIRE(rhi::DestroyDevice(device) == rhi::DeviceStatus::Ready);
    }
}

namespace
{
struct BorrowedMetal final
{
    id<MTLDevice> Device = nil;
    id<MTLCommandQueue> Queue = nil;
    usize Retained = 0;
    usize Released = 0;
    static bool Retain(void* context) noexcept
    {
        ++static_cast<BorrowedMetal*>(context)->Retained;
        return true;
    }
    static void Release(void* context) noexcept
    {
        ++static_cast<BorrowedMetal*>(context)->Released;
    }
};
} // namespace

TEST_CASE("Metal labels named textures and balances nested scopes across submission", "[rhi][macos][gpu][annotation]")
{
    Guard guard;
    BorrowedMetal source;
    source.Device = MTLCreateSystemDefaultDevice();
    if (source.Device == nil)
    {
        SKIP("No Metal adapter on this host");
    }
    source.Queue = [source.Device newCommandQueue];
    REQUIRE(source.Queue != nil);
    const rhi::NativeDeviceDescription native
    {
        .Identity =
        {
            .Api = rhi::Backend::Metal,
            .Device = rhi::NativeLogicalDevice{(__bridge void*)source.Device},
            .CommandQueue = rhi::NativeCommandQueue{(__bridge void*)source.Queue},
        },
        .Lifetime = { .Context = &source, .Retain = BorrowedMetal::Retain, .Release = BorrowedMetal::Release },
        .SerializedOwnerQueue = true,
    };
    rhi::DeviceDescription description;
    description.Required.PortableRaster = true;
    rhi::DeviceHandle device;
    rhi::SurfaceHandle surface;
    constexpr uint32 EXTENT = 4;
    REQUIRE(rhi::CreateNativeDevice({}, native, description, EXTENT, EXTENT, device, surface) ==
            rhi::DeviceStatus::Ready);
    rhi::TextureHandle texture;
    REQUIRE(rhi::CreateTexture(device, { .Width = EXTENT, .Height = EXTENT, .Attachment = true }, {}, texture) ==
            rhi::RasterStatus::Ready);
    constexpr char NAME[] = "World/MainView/Opaque";
    REQUIRE(rhi::SetDebugName(device, texture, {NAME, sizeof(NAME) - 1}) == rhi::RasterStatus::Ready);
    rhi::GpuScopeDescription view;
    rhi::GpuScopeDescription pass;
    REQUIRE(rhi::MakeGpuScope(1, {"Viewport/Scene", sizeof("Viewport/Scene") - 1}, view) == true);
    REQUIRE(rhi::MakeGpuScope(2, {"Graph/Opaque", sizeof("Graph/Opaque") - 1}, pass) == true);
    REQUIRE(rhi::BeginFrame(device, surface) == rhi::DeviceStatus::Ready);
    REQUIRE(rhi::BeginGpuScope(device, view) == rhi::RasterStatus::Ready);
    {
        const rhi::GpuScope scope(device, pass);
        REQUIRE(rhi::BeginRasterPass(device, { .Color = texture }) == rhi::RasterStatus::Ready);
    }
    // "Viewport/Scene" stays open; committing the frame must close its debug group.
    rhi::SubmissionToken producer;
    REQUIRE(rhi::EndFrame(device, producer) == rhi::RasterStatus::Ready);
    CHECK(rhi::EndGpuScope(device) == rhi::RasterStatus::InvalidState);
    rhi::NativeDeviceLease lease;
    REQUIRE(rhi::AcquireNativeDevice(device, lease) == rhi::RasterStatus::Ready);
    rhi::NativeTextureRead read;
    rhi::NativeTextureInfo exported;
    REQUIRE(rhi::AcquireNativeTextureRead(lease, native.Identity, texture, producer, read, exported) ==
            rhi::RasterStatus::Ready);
    id<MTLTexture> nativeTexture = (__bridge id<MTLTexture>)exported.MetalTexture.GetObject();
    REQUIRE(nativeTexture != nil);
    CHECK([nativeTexture.label isEqualToString:@"World/MainView/Opaque"] == YES);
    REQUIRE(rhi::DrainNativeTextureRead(read) == rhi::RasterStatus::Ready);
    // Clearing the name clears the native label.
    REQUIRE(rhi::SetDebugName(device, texture, {}) == rhi::RasterStatus::Ready);
    CHECK(nativeTexture.label == nil);
    REQUIRE(rhi::ReleaseNativeDevice(lease) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::Destroy(device, texture) == rhi::RasterStatus::Ready);
    rhi::Shutdown();
    CHECK(source.Retained == source.Released);
}

TEST_CASE("R14a Metal lists system adapters and starts on the selected one", "[rhi][macos][gpu][adapter]")
{
    Guard guard;
    rhi::AdapterCatalog catalog;
    REQUIRE(rhi::GetAdapterCatalog(catalog) == rhi::AdapterStatus::Ready);
    CHECK(catalog.Api == rhi::Backend::Metal);
    CHECK(catalog.ReportedCount >= catalog.Count);
    if (catalog.Count == 0)
    {
        SKIP("No Metal adapter on this host");
    }
    @autoreleasepool
    {
        // The system default device must be in the catalog under its registry ID.
        id<MTLDevice> systemDevice = MTLCreateSystemDefaultDevice();
        REQUIRE(systemDevice != nil);
        bool hasSystemDevice = false;
        for (usize i = 0; i < catalog.Count; ++i)
        {
            uint64 registryId = 0;
            std::memcpy(&registryId, catalog.Adapters[i].Identity.Bytes.GetData(), sizeof(registryId));
            hasSystemDevice = hasSystemDevice || registryId == systemDevice.registryID;
            CHECK(catalog.Adapters[i].Identity.Api == rhi::Backend::Metal);
            CHECK(catalog.Adapters[i].Name.IsEmpty() == false);
        }
        CHECK(hasSystemDevice);
    }
    usize selected = catalog.Count;
    for (usize i = 0; i < catalog.Count && selected == catalog.Count; ++i)
    {
        selected = catalog.Adapters[i].HasBackendBaseline == true ? i : selected;
    }
    if (selected == catalog.Count)
    {
        SKIP("No Metal adapter meets the backend baseline");
    }
    const rhi::AdapterInfo& adapter = catalog.Adapters[selected];
    rhi::DeviceDescription description;
    description.Adapter = adapter.Identity;
    rhi::DeviceHandle device;
    rhi::SurfaceHandle surface;
    REQUIRE(rhi::CreateDevice({}, { .Width = 17, .Height = 9 }, description, device, surface) ==
            rhi::DeviceStatus::Ready);
    rhi::DeviceInfo info;
    REQUIRE(rhi::GetDeviceInfo(device, info) == rhi::DeviceStatus::Ready);
    CHECK(info.Adapter.Identity == adapter.Identity);
    CHECK(info.Adapter.Name.GetView() == adapter.Name.GetView());
    CHECK(info.Adapter.Identity.DriverId == 0);
    CHECK(info.Adapter.Driver.Kind == rhi::AdapterDriverKind::Unavailable);
    CHECK(info.Adapter.DriverVersion == 0);
    rhi::MeasurementAdapter measurement;
    REQUIRE(rhi::GetMeasurementAdapter(device, measurement) == rhi::RasterStatus::Ready);
    CHECK(measurement.Driver.Kind == rhi::AdapterDriverKind::Unavailable);
    CHECK(measurement.Driver.NativeId == 0);
    CHECK(measurement.Driver.Name.IsEmpty() == true);
    CHECK(measurement.Driver.Info.IsEmpty() == true);
    CHECK(measurement.DriverVersion == 0);
    // Enabled limits come from the negotiated profile, never above the raw claim.
    CHECK(info.Startup.Capabilities.MaxFrameDimension2D <= adapter.MaxTextureDimension2D);
    // The catalog stays available, unchanged, while a session is live.
    rhi::AdapterCatalog during;
    REQUIRE(rhi::GetAdapterCatalog(during) == rhi::AdapterStatus::Ready);
    CHECK(during.Count == catalog.Count);
    CHECK(during.Adapters[selected].Identity == adapter.Identity);
    REQUIRE(rhi::DestroyDevice(device) == rhi::DeviceStatus::Ready);

    // An identity absent from the catalog publishes no device.
    description.Adapter.Bytes.Fill(0xFF);
    rhi::StartupInfo failure;
    surface = {};
    CHECK(rhi::CreateDevice({}, { .Width = 17, .Height = 9 }, description, device, surface, &failure) ==
          rhi::DeviceStatus::Failed);
    CHECK(failure.Error == rhi::StartupError::AdapterUnavailable);
    CHECK(device == rhi::DeviceHandle{});
    description.Adapter.Api = rhi::Backend::Vulkan;
    CHECK(rhi::ValidateDeviceDescription(description) == rhi::DeviceStatus::InvalidDescription);
}

namespace
{
/// Clear one surface of `device` to a colour and read back its headless target.
void ClearAndRead(rhi::DeviceHandle device,
                  rhi::SurfaceHandle surface,
                  const rhi::FrameTarget& target,
                  BorrowedView<uint8> pixels)
{
    REQUIRE(rhi::SetFrameTarget(device, surface, target) == rhi::DeviceStatus::Ready);
    REQUIRE(rhi::BeginFrame(device, surface) == rhi::DeviceStatus::Ready);
    rhi::FrameInfo frame;
    REQUIRE(rhi::GetFrameInfo(device, surface, frame) == rhi::DeviceStatus::Ready);
    CHECK(frame.Width == target.Width);
    CHECK(frame.Height == target.Height);
    REQUIRE(rhi::EndFrame(device) == rhi::DeviceStatus::Ready);
    REQUIRE(rhi::backend::ReadHeadlessPixels({pixels.GetDataOrNull(), pixels.GetSize()}));
}
bool IsFilled(BorrowedView<const uint8> pixels, uint8 red, uint8 green, uint8 blue) noexcept
{
    for (usize i = 0; i < pixels.GetSize(); i += 4)
    {
        const uint8* pixel = pixels.GetDataOrNull() + i;
        if (pixel[0] != red || pixel[1] != green || pixel[2] != blue || pixel[3] != 255)
        {
            return false;
        }
    }
    return true;
}
} // namespace

TEST_CASE("R14b Metal surfaces of one device acquire, resize and retire independently", "[rhi][macos][gpu][surface]")
{
    Guard guard;
    rhi::DeviceHandle device;
    rhi::SurfaceHandle primary;
    if (rhi::CreateDevice({}, { .Width = 17, .Height = 9 }, {}, device, primary) != rhi::DeviceStatus::Ready)
    {
        SKIP("No Metal adapter on this host");
    }
    rhi::SurfaceHandle second;
    REQUIRE(rhi::CreateSurface(device, { .Width = 11, .Height = 5 }, second) == rhi::DeviceStatus::Ready);

    uint8 primaryPixels[17 * 9 * 4]{};
    ClearAndRead(device, primary, { .Width = 17, .Height = 9, .Red = 1, .Alpha = 1 }, primaryPixels);
    CHECK(IsFilled(primaryPixels, 255, 0, 0));
    uint8 smallPixels[11 * 5 * 4]{};
    ClearAndRead(device, second, { .Width = 11, .Height = 5, .Green = 1, .Alpha = 1 }, smallPixels);
    CHECK(IsFilled(smallPixels, 0, 255, 0));

    // Resizing the second surface leaves the primary target and its contents unchanged.
    uint8 resizedPixels[23 * 7 * 4]{};
    ClearAndRead(device, second, { .Width = 23, .Height = 7, .Blue = 1, .Alpha = 1 }, resizedPixels);
    CHECK(IsFilled(resizedPixels, 0, 0, 255));
    REQUIRE(rhi::BeginFrame(device, primary) == rhi::DeviceStatus::Ready);
    rhi::FrameInfo frame;
    REQUIRE(rhi::GetFrameInfo(device, primary, frame) == rhi::DeviceStatus::Ready);
    CHECK(frame.Width == 17);
    CHECK(frame.Height == 9);
    REQUIRE(rhi::EndFrame(device) == rhi::DeviceStatus::Ready);
    REQUIRE(rhi::backend::ReadHeadlessPixels(primaryPixels));
    CHECK(IsFilled(primaryPixels, 255, 0, 0));

    // Readback waited for every frame, so render completion is observed; headless presents nothing.
    rhi::SurfaceInfo info;
    REQUIRE(rhi::GetSurfaceInfo(device, second, info) == rhi::DeviceStatus::Ready);
    CHECK(info.State == rhi::SurfaceState::Ready);
    CHECK(info.Width == 23);
    CHECK(info.SubmittedFrames == 2);
    CHECK(info.RenderedFrames == 2);
    CHECK(info.PresentedFrames == 0);
    REQUIRE(rhi::GetSurfaceInfo(device, primary, info) == rhi::DeviceStatus::Ready);
    CHECK(info.IsPrimary);
    CHECK(info.SubmittedFrames == 2);
    CHECK(info.RenderedFrames == 2);

    // Retiring the second surface leaves the device and its primary surface working.
    const rhi::SurfaceHandle retired = second;
    REQUIRE(rhi::DestroySurface(device, second) == rhi::DeviceStatus::Ready);
    CHECK(rhi::BeginFrame(device, retired) == rhi::DeviceStatus::InvalidHandle);
    ClearAndRead(device, primary, { .Width = 17, .Height = 9, .Red = 1, .Green = 1, .Alpha = 1 }, primaryPixels);
    CHECK(IsFilled(primaryPixels, 255, 255, 0));
    REQUIRE(rhi::DestroyDevice(device) == rhi::DeviceStatus::Ready);
}

TEST_CASE("R14b Metal loses a created Cocoa surface whose view leaves its window", "[rhi][macos][cocoa][gpu][surface]")
{
    if (std::getenv("LUDUS_TEST_COCOA") == nullptr)
    {
        SKIP("Set LUDUS_TEST_COCOA=1 with a WindowServer session");
    }
    @autoreleasepool
    {
        Guard guard;
        using namespace ludus::platform;
        WindowManager manager;
        REQUIRE(manager.Initialize({}));
        UniquePtr<Window> first;
        UniquePtr<Window> second;
        REQUIRE(manager.CreateWindow({ .Name = "R14b primary", .Width = 160, .Height = 120 }, first));
        REQUIRE(manager.CreateWindow({ .Name = "R14b second", .Width = 96, .Height = 64 }, second));
        // Destroy the connections before the borrowed views on assertion failure.
        Guard connectionGuard;
        const NativeWindowInfo primaryWindow = first->GetNativeWindowInfo();
        const NativeWindowInfo secondWindow = second->GetNativeWindowInfo();
        NSView* secondView = (__bridge NSView*)secondWindow.CocoaView;
        NSWindow* secondNative = (__bridge NSWindow*)secondWindow.CocoaWindow;
        CALayer* previous = secondView.layer;
        const BOOL wantsLayer = secondView.wantsLayer;
        rhi::DeviceHandle device;
        rhi::SurfaceHandle primary;
        REQUIRE(rhi::CreateDevice({}, primaryWindow, {}, device, primary) == rhi::DeviceStatus::Ready);
        rhi::SurfaceHandle surface;
        CHECK(rhi::CreateSurface(device, primaryWindow, surface) == rhi::DeviceStatus::InvalidDescription);
        REQUIRE(rhi::CreateSurface(device, secondWindow, surface) == rhi::DeviceStatus::Ready);
        CHECK([secondView.layer isKindOfClass:[CAMetalLayer class]]);
        REQUIRE(rhi::SetFrameTarget(device, surface, { .Width = 96, .Height = 64, .Blue = 1, .Alpha = 1 }) ==
                rhi::DeviceStatus::Ready);
        REQUIRE(rhi::BeginFrame(device, surface) == rhi::DeviceStatus::Ready);
        REQUIRE(rhi::EndFrame(device) == rhi::DeviceStatus::Ready);
        rhi::SurfaceInfo info;
        REQUIRE(rhi::GetSurfaceInfo(device, surface, info) == rhi::DeviceStatus::Ready);
        CHECK(info.System == WindowSystem::Cocoa);
        CHECK(info.SubmittedFrames == 1);
        CHECK(info.PresentedFrames == 1);

        // Replace the borrowed content view: the surface is lost and its view's layer restored.
        NSView* replacement = [[NSView alloc] initWithFrame:secondView.frame];
        secondNative.contentView = replacement;
        CHECK(rhi::BeginFrame(device, surface) == rhi::DeviceStatus::SurfaceLost);
        CHECK(secondView.layer == previous);
        CHECK(secondView.wantsLayer == wantsLayer);
        REQUIRE(rhi::GetSurfaceInfo(device, surface, info) == rhi::DeviceStatus::Ready);
        CHECK(info.State == rhi::SurfaceState::Lost);
        CHECK(info.PresentedFrames == 1);
        rhi::DeviceInfo deviceInfo;
        CHECK(rhi::GetDeviceInfo(device, deviceInfo) == rhi::DeviceStatus::Ready);
        REQUIRE(rhi::SetFrameTarget(device, primary, { .Width = 160, .Height = 120, .Green = 1, .Alpha = 1 }) ==
                rhi::DeviceStatus::Ready);
        REQUIRE(rhi::BeginFrame(device, primary) == rhi::DeviceStatus::Ready);
        REQUIRE(rhi::EndFrame(device) == rhi::DeviceStatus::Ready);
        REQUIRE(rhi::DestroySurface(device, surface) == rhi::DeviceStatus::Ready);
        secondNative.contentView = secondView;
        REQUIRE(rhi::DestroyDevice(device) == rhi::DeviceStatus::Ready);
    }
}

namespace
{
/// Destroy every device a test left live, so a failed REQUIRE does not leak an owner.
struct OwnerCleanup final
{
    StaticArray<rhi::DeviceHandle, rhi::MAX_DEVICE_OWNERS> Devices{};
    ~OwnerCleanup()
    {
        for (rhi::DeviceHandle& device : Devices)
        {
            static_cast<void>(rhi::DestroyDevice(device));
        }
    }
};
} // namespace

TEST_CASE("Metal keeps discard-only surface depth in tile memory", "[rhi][macos][gpu]")
{
    Guard guard;
    OwnerCleanup owners;
    id<MTLDevice> nativeDeviceOrNull = MTLCreateSystemDefaultDevice();
    if (nativeDeviceOrNull == nil)
    {
        SKIP("No Metal adapter on this host");
    }
    constexpr uint32 WIDTH = 8;
    constexpr uint32 HEIGHT = 4;
    rhi::DeviceDescription description;
    description.Required.PortableRaster = true;
    rhi::SurfaceHandle surface;
    REQUIRE(rhi::CreateDevice({}, { .Width = WIDTH, .Height = HEIGHT }, description, owners.Devices[0], surface) ==
            rhi::DeviceStatus::Ready);
    const rhi::DeviceHandle device = owners.Devices[0];
    const bool hasMemorylessSupport = [nativeDeviceOrNull supportsFamily:MTLGPUFamilyApple2] == YES;

    rhi::RasterShaderHandle vertex;
    rhi::RasterShaderHandle fragment;
    REQUIRE(rhi::CreateRasterShader(device,
                                    {
                                        .Artifact = Description(rhi::ShaderStage::Vertex, "vertexMain"),
                                        .Inputs = {},
                                        .Bindings = {},
                                    },
                                    vertex) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::CreateRasterShader(device,
                                    {
                                        .Artifact = Description(rhi::ShaderStage::Fragment, "greenMain"),
                                        .Inputs = {},
                                        .Bindings = {},
                                    },
                                    fragment) == rhi::RasterStatus::Ready);
    rhi::BindingLayoutHandle layout;
    rhi::BindingSetHandle bindings;
    REQUIRE(rhi::CreateBindingLayout(device, {}, layout) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::CreateBindingSet(device, layout, {}, bindings) == rhi::RasterStatus::Ready);
    rhi::RasterPipelineHandle pipeline;
    REQUIRE(rhi::CreateRasterPipeline(device,
                                      {
                                          .Vertex = vertex,
                                          .Fragment = fragment,
                                          .Layout = layout,
                                          .Streams = {},
                                          .Attributes = {},
                                          .Depth = true,
                                      },
                                      pipeline) == rhi::RasterStatus::Ready);
    const uint16 indices[]{0, 1, 2};
    rhi::BufferHandle indexBuffer;
    REQUIRE(rhi::CreateBuffer(device,
                              { .Role = rhi::BufferRole::Index16, .Size = sizeof(indices) },
                              {reinterpret_cast<const uint8*>(indices), sizeof(indices)},
                              indexBuffer) == rhi::RasterStatus::Ready);
    const rhi::RasterDraw draw
    {
        .Pipeline = pipeline,
        .Bindings = bindings,
        .Vertices = {},
        .Indices = indexBuffer,
        .IndexCount = 3,
        .VertexCount = 3,
    };

    REQUIRE(rhi::BeginFrame(device, surface) == rhi::DeviceStatus::Ready);
    rhi::backend::MetalSurfaceDepthAllocations allocations = rhi::backend::GetMetalSurfaceDepthAllocations();
    CHECK(allocations.HasMemorylessTexture == hasMemorylessSupport);
    CHECK(allocations.MemorylessBytes == 0);
    CHECK((allocations.PrivateBytes == 0) == hasMemorylessSupport);
    rhi::RasterPassDescription pass;
    REQUIRE(rhi::BeginRasterPass(device, pass) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::DrawIndexed(device, draw) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::EndFrame(device) == rhi::DeviceStatus::Ready);
    uint8 pixels[WIDTH * HEIGHT * 4]{};
    REQUIRE(rhi::backend::ReadHeadlessPixels(pixels));
    constexpr uint8 GREEN[]{0, 255, 0, 255};
    for (usize i = 0; i < sizeof(pixels); i += sizeof(GREEN))
    {
        CHECK(std::memcmp(pixels + i, GREEN, sizeof(GREEN)) == 0);
    }

    REQUIRE(rhi::BeginFrame(device, surface) == rhi::DeviceStatus::Ready);
    pass.Clear[0] = 1;
    pass.Clear[3] = 1;
    pass.ClearDepth = 0;
    pass.DepthStore = rhi::RasterStore::Store;
    REQUIRE(rhi::BeginRasterPass(device, pass) == rhi::RasterStatus::Ready);
    allocations = rhi::backend::GetMetalSurfaceDepthAllocations();
    CHECK(allocations.HasMemorylessTexture == hasMemorylessSupport);
    CAPTURE(allocations.MemorylessBytes, allocations.PrivateBytes);
    CHECK(allocations.PrivateBytes > 0);
    pass.ColorLoad = rhi::RasterLoad::Load;
    pass.DepthLoad = rhi::RasterLoad::Load;
    pass.DepthStore = rhi::RasterStore::Discard;
    REQUIRE(rhi::BeginRasterPass(device, pass) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::DrawIndexed(device, draw) == rhi::RasterStatus::Ready);
    CHECK(rhi::BeginRasterPass(device, pass) == rhi::RasterStatus::InvalidDescription);
    REQUIRE(rhi::EndFrame(device) == rhi::DeviceStatus::Ready);
    REQUIRE(rhi::backend::ReadHeadlessPixels(pixels));
    constexpr uint8 RED[]{255, 0, 0, 255};
    for (usize i = 0; i < sizeof(pixels); i += sizeof(RED))
    {
        CHECK(std::memcmp(pixels + i, RED, sizeof(RED)) == 0);
    }

    REQUIRE(rhi::SetFrameTarget(device, surface, { .Width = WIDTH + 1, .Height = HEIGHT }) == rhi::DeviceStatus::Ready);
    REQUIRE(rhi::BeginFrame(device, surface) == rhi::DeviceStatus::Ready);
    CHECK(rhi::GetFrameInfo().Width == WIDTH + 1);
    allocations = rhi::backend::GetMetalSurfaceDepthAllocations();
    CHECK(allocations.HasMemorylessTexture == hasMemorylessSupport);
    CHECK(allocations.MemorylessBytes == 0);
    CHECK((allocations.PrivateBytes == 0) == hasMemorylessSupport);
    REQUIRE(rhi::EndFrame(device) == rhi::DeviceStatus::Ready);
}

namespace
{
/// Room for the first capture in a process, whose native stop takes several seconds.
constexpr uint64 CAPTURE_DEADLINE_MILLISECONDS = 120'000;
constexpr uint32 CAPTURE_EXTENT = 16;
constexpr char CAPTURE_TEXTURE[] = "Capture/SceneColor";
constexpr char CAPTURE_DEPTH[] = "Capture/SceneColor/Depth";
constexpr char CAPTURE_VIEW[] = "Capture/View";
constexpr char CAPTURE_PASS[] = "Capture/OffscreenPass";

/// Whether MTL_CAPTURE_ENABLED inserted Apple's capture layer before Metal started.
bool IsMetalCaptureEnabled()
{
    return [[MTLCaptureManager sharedCaptureManager] supportsDestination:MTLCaptureDestinationGPUTraceDocument] == YES;
}
/// A fresh, empty directory removed with its captures when the test ends.
struct CaptureDirectory final
{
    NSString* Path = [NSTemporaryDirectory()
        stringByAppendingPathComponent:[NSString stringWithFormat:@"ludus-metal-capture-%@", [NSUUID UUID].UUIDString]];
    CaptureDirectory()
    {
        REQUIRE([[NSFileManager defaultManager] createDirectoryAtPath:Path
                                          withIntermediateDirectories:YES
                                                           attributes:nil
                                                                error:nil] == YES);
    }
    ~CaptureDirectory()
    {
        [[NSFileManager defaultManager] removeItemAtPath:Path error:nil];
    }
    [[nodiscard]] rhi::GraphicsCaptureRequest MakeRequest() const
    {
        return
        {
            .Destination = {Path.UTF8String, std::strlen(Path.UTF8String)},
            .DeadlineMilliseconds = CAPTURE_DEADLINE_MILLISECONDS,
            .Target = {},
        };
    }
    [[nodiscard]] NSArray<NSString*>* GetEntries() const
    {
        return [[[NSFileManager defaultManager] contentsOfDirectoryAtPath:Path error:nil]
            sortedArrayUsingSelector:@selector(compare:)];
    }
    [[nodiscard]] NSString* GetPath(const char* name) const
    {
        return [Path stringByAppendingPathComponent:[NSString stringWithUTF8String:name]];
    }
};
rhi::GraphicsCaptureReport GetReport(rhi::GraphicsCaptureIdentity identity)
{
    rhi::GraphicsCaptureReport report;
    REQUIRE(rhi::GetGraphicsCaptureReport(identity, report) == rhi::GraphicsCaptureError::None);
    return report;
}
/// Leading bytes of each file that DescribeTrace reports, enough for a container or compression signature.
constexpr usize TRACE_SIGNATURE_BYTES = 8;
/// Every regular file of the .gputrace bundle at any depth, relative to the bundle.
NSArray<NSString*>* GetTraceFiles(NSString* bundle)
{
    NSMutableArray<NSString*>* files = [NSMutableArray array];
    NSFileManager* manager = [NSFileManager defaultManager];
    for (NSString* entry in [manager enumeratorAtPath:bundle])
    {
        BOOL isDirectory = NO;
        if ([manager fileExistsAtPath:[bundle stringByAppendingPathComponent:entry] isDirectory:&isDirectory] == YES &&
            isDirectory == NO)
        {
            [files addObject:entry];
        }
    }
    return files;
}
/// True when some file of the .gputrace bundle, at any depth, holds `text` as UTF-8 or UTF-16LE. Traces written on
/// macOS 26 record labels as UTF-8 in a top-level file; batch 45934093190's macOS 15 runner found neither there.
bool DoesTraceContain(NSString* bundle, const char* text)
{
    NSData* utf8 = [NSData dataWithBytes:text length:std::strlen(text)];
    NSData* utf16 = [[NSString stringWithUTF8String:text] dataUsingEncoding:NSUTF16LittleEndianStringEncoding];
    for (NSString* entry in GetTraceFiles(bundle))
    {
        NSData* bytes = [NSData dataWithContentsOfFile:[bundle stringByAppendingPathComponent:entry]];
        if (bytes == nil)
        {
            continue;
        }
        for (NSData* needle in @[ utf8, utf16 ])
        {
            if ([bytes rangeOfData:needle options:0 range:NSMakeRange(0, bytes.length)].location != NSNotFound)
            {
                return true;
            }
        }
    }
    return false;
}
/// One line per file of the bundle: its path, byte count and leading bytes in hexadecimal, so a failed
/// DoesTraceContain shows what the platform's trace format holds.
NSString* DescribeTrace(NSString* bundle)
{
    NSMutableString* description = [NSMutableString string];
    for (NSString* entry in GetTraceFiles(bundle))
    {
        NSData* bytes = [NSData dataWithContentsOfFile:[bundle stringByAppendingPathComponent:entry]];
        const usize count = bytes == nil ? 0 : bytes.length;
        [description appendFormat:@"\n%@ %zu bytes:", entry, count];
        const uint8* data = bytes == nil ? nullptr : static_cast<const uint8*>(bytes.bytes);
        for (usize i = 0; i < count && i < TRACE_SIGNATURE_BYTES; ++i)
        {
            [description appendFormat:@" %02x", data[i]];
        }
    }
    return description;
}

/// The hosted macOS 15 Paravirtual adapter writes a Metal trace index, metadata and a library store, with no
/// command/resource records to inspect. Require this specific bundle shape before limiting the checks to capture I/O.
bool IsParavirtualLibraryTrace(NSString* bundle, const rhi::AdapterInfo& adapter)
{
    if (adapter.Name.GetView() != "Apple Paravirtual device")
    {
        return false;
    }
    NSArray<NSString*>* files = GetTraceFiles(bundle);
    constexpr usize PARAVIRTUAL_TRACE_FILE_COUNT = 3;
    if (files.count != PARAVIRTUAL_TRACE_FILE_COUNT)
    {
        return false;
    }
    for (NSString* entry in @[ @"index", @"metadata", @"store0" ])
    {
        if ([files containsObject:entry] == NO)
        {
            return false;
        }
        NSData* bytesOrNil = [NSData dataWithContentsOfFile:[bundle stringByAppendingPathComponent:entry]];
        if (bytesOrNil == nil || bytesOrNil.length == 0)
        {
            return false;
        }
    }
    return true;
}
} // namespace

TEST_CASE("Metal compiles compute libraries with safe math at the requested level", "[rhi][macos]")
{
    // Both compute library paths (raster compute stages and the native ray library) configure their options here.
    // Size keeps the reference optical kernel's compile under the compiler service's 500 MB soft memory limit.
    MTLCompileOptions* options = [MTLCompileOptions new];
    REQUIRE(options.optimizationLevel == MTLLibraryOptimizationLevelDefault);
    // Render-graph ray kernels keep state across noinline calls, which the size level corrupted on an Apple M5.
    ludus::graphics::rhi::internal::ConfigureMetalComputeLibrary(options, MTLLibraryOptimizationLevelSize);
    CHECK(options.optimizationLevel == MTLLibraryOptimizationLevelSize);
    ludus::graphics::rhi::internal::ConfigureMetalComputeLibrary(options, MTLLibraryOptimizationLevelDefault);
    CHECK(options.optimizationLevel == MTLLibraryOptimizationLevelDefault);
    if (@available(macOS 15.0, *)) // ludus-style: magic-number Metal mathMode availability version
    {
        CHECK(options.mathMode == MTLMathModeSafe);
    }
    else
    {
        CHECK(options.fastMathEnabled == NO);
    }
}

TEST_CASE("Metal retries a compiler step only after an internal compiler failure", "[rhi][macos]")
{
    namespace internal = ludus::graphics::rhi::internal;
    NSError* internalFailure = [NSError errorWithDomain:@"CompilerError" code:MTLLibraryErrorInternal userInfo:nil];
    NSError* sourceError = [NSError errorWithDomain:MTLLibraryErrorDomain
                                               code:MTLLibraryErrorCompileFailure
                                           userInfo:nil];
    CHECK(internal::ShouldRetryMetalCompile(internalFailure) == true);
    CHECK(internal::ShouldRetryMetalCompile(sourceError) == false);
    CHECK(internal::ShouldRetryMetalCompile(nil) == false);
    CHECK(internal::METAL_COMPILE_ATTEMPTS == 4);

    // Every library compile and pipeline-state creation shares RetryMetalCompile: an internal failure is
    // attempted METAL_COMPILE_ATTEMPTS times and reports each repeat with the attempts already made; a source
    // error is attempted once. Both return nil with the
    // last attempt's error.
    for (NSError* failure : {internalFailure, sourceError})
    {
        uint32 compiles = 0;
        uint32 reports = 0;
        NSError* errorOrNull = nil;
        id<MTLComputePipelineState> pipelineOrNull = internal::RetryMetalCompile<id<MTLComputePipelineState>>(
            [&](NSError** outError) -> id<MTLComputePipelineState> {
                ++compiles;
                *outError = failure;
                return nil;
            },
            [&](uint32 attempts) {
                ++reports;
                CHECK(attempts == reports);
            },
            &errorOrNull);
        const bool isInternal = failure == internalFailure;
        CHECK(pipelineOrNull == nil);
        CHECK(errorOrNull == failure);
        CHECK(compiles == (isInternal == true ? internal::METAL_COMPILE_ATTEMPTS : 1));
        CHECK(reports == (isInternal == true ? internal::METAL_COMPILE_ATTEMPTS - 1 : 0));
    }
}

TEST_CASE("G2 Metal capture requires startup enablement and never writes without it",
          "[rhi][macos][gpu][graphics-capture]")
{
    Guard guard;
    rhi::DeviceDescription description;
    rhi::DeviceHandle device;
    rhi::SurfaceHandle surface;
    if (rhi::CreateDevice({}, { .Width = CAPTURE_EXTENT, .Height = CAPTURE_EXTENT }, description, device, surface) !=
        rhi::DeviceStatus::Ready)
    {
        SKIP("No Metal adapter on this host");
    }
    rhi::GraphicsCaptureCapabilities capabilities;
    REQUIRE(rhi::GetGraphicsCaptureCapabilities(device, capabilities) == rhi::GraphicsCaptureError::None);
    CHECK(capabilities.HasAdapter == true);
    CHECK(capabilities.Tool == rhi::GraphicsCaptureTool::Metal);
    CHECK(capabilities.CanCaptureOffscreen == true);
    CHECK(capabilities.IsExternalCaptureActive == false);
    if (IsMetalCaptureEnabled() == true)
    {
        CHECK(capabilities.CanCaptureFrame == true);
        CHECK(capabilities.Unavailable == rhi::GraphicsCaptureError::None);
        REQUIRE(rhi::DestroyDevice(device) == rhi::DeviceStatus::Ready);
        SKIP("MTL_CAPTURE_ENABLED is set; the capture cases below cover this process");
    }
    CHECK(capabilities.IsRestartRequired == true);
    CHECK(capabilities.IsToolAttached == false);
    CHECK(capabilities.CanCaptureFrame == false);
    CHECK(capabilities.Unavailable == rhi::GraphicsCaptureError::RestartRequired);
    const CaptureDirectory directory;
    rhi::GraphicsCaptureIdentity identity{ .Session = 7, .Request = 9 };
    CHECK(rhi::RequestGraphicsCapture(device, directory.MakeRequest(), identity) ==
          rhi::GraphicsCaptureError::RestartRequired);
    CHECK(identity == rhi::GraphicsCaptureIdentity{ .Session = 7, .Request = 9 });
    REQUIRE(rhi::BeginFrame(device, surface) == rhi::DeviceStatus::Ready);
    REQUIRE(rhi::EndFrame(device) == rhi::DeviceStatus::Ready);
    CHECK(directory.GetEntries().count == 0);
    REQUIRE(rhi::DestroyDevice(device) == rhi::DeviceStatus::Ready);
}

TEST_CASE("G2 Metal captures named offscreen frames to verified .gputrace documents",
          "[rhi][macos][gpu][graphics-capture]")
{
    if (IsMetalCaptureEnabled() == false)
    {
        SKIP("Run with MTL_CAPTURE_ENABLED=1 (ctest: ludus_rhi_metal_capture_tests)");
    }
    @autoreleasepool
    {
        Guard guard;
        rhi::DeviceDescription description;
        description.Required.PortableRaster = true;
        rhi::DeviceHandle device;
        rhi::SurfaceHandle surface;
        REQUIRE(rhi::CreateDevice({},
                                  {
                                      .Width = CAPTURE_EXTENT,
                                      .Height = CAPTURE_EXTENT,
                                  },
                                  description,
                                  device,
                                  surface) == rhi::DeviceStatus::Ready);
        rhi::DeviceInfo deviceInfo;
        REQUIRE(rhi::GetDeviceInfo(device, deviceInfo) == rhi::DeviceStatus::Ready);
        rhi::ShaderHandle vertex;
        rhi::ShaderHandle fragment;
        rhi::UniformHandle uniform;
        rhi::PipelineHandle pipeline;
        constexpr float32 COLOR[] = {0.25F, 0.5F, 0.75F, 1};
        REQUIRE(rhi::CreateShader(device, Description(rhi::ShaderStage::Vertex, "vertexMain"), vertex) ==
                rhi::ResourceStatus::Ready);
        REQUIRE(rhi::CreateShader(device,
                                  Description(rhi::ShaderStage::Fragment, "fragmentMain", sizeof(COLOR)),
                                  fragment) == rhi::ResourceStatus::Ready);
        REQUIRE(rhi::CreateUniform(device, sizeof(COLOR), uniform) == rhi::ResourceStatus::Ready);
        REQUIRE(rhi::CreatePipeline(device, {vertex, fragment, uniform}, pipeline) == rhi::ResourceStatus::Ready);
        rhi::TextureHandle texture;
        REQUIRE(rhi::CreateTexture(device,
                                   { .Width = CAPTURE_EXTENT, .Height = CAPTURE_EXTENT, .Attachment = true },
                                   {},
                                   texture) == rhi::RasterStatus::Ready);
        REQUIRE(rhi::SetDebugName(device, texture, {CAPTURE_TEXTURE, sizeof(CAPTURE_TEXTURE) - 1}) ==
                rhi::RasterStatus::Ready);
        rhi::GpuScopeDescription view;
        rhi::GpuScopeDescription pass;
        REQUIRE(rhi::MakeGpuScope(1, {CAPTURE_VIEW, sizeof(CAPTURE_VIEW) - 1}, view) == true);
        REQUIRE(rhi::MakeGpuScope(2, {CAPTURE_PASS, sizeof(CAPTURE_PASS) - 1}, pass) == true);
        // A frame holds either the legacy fullscreen draw or raster passes, so the two captures
        // below cover one of each: shader source first, then the named texture and pass.
        const auto renderFrame = [&](bool isRasterFrame) {
            REQUIRE(rhi::SetFrameTarget(device, surface, { .Width = CAPTURE_EXTENT, .Height = CAPTURE_EXTENT }) ==
                    rhi::DeviceStatus::Ready);
            REQUIRE(rhi::BeginFrame(device, surface) == rhi::DeviceStatus::Ready);
            REQUIRE(rhi::BeginGpuScope(device, view) == rhi::RasterStatus::Ready);
            if (isRasterFrame == true)
            {
                const rhi::GpuScope scope(device, pass);
                REQUIRE(rhi::BeginRasterPass(device, { .Color = texture }) == rhi::RasterStatus::Ready);
            }
            else
            {
                REQUIRE(rhi::UpdateUniform(device, uniform, {reinterpret_cast<const uint8*>(COLOR), sizeof(COLOR)}) ==
                        rhi::ResourceStatus::Ready);
                REQUIRE(rhi::DrawFullscreen(device, pipeline) == rhi::ResourceStatus::Ready);
            }
            REQUIRE(rhi::EndGpuScope(device) == rhi::RasterStatus::Ready);
            REQUIRE(rhi::EndFrame(device) == rhi::DeviceStatus::Ready);
        };
        renderFrame(true);
        const CaptureDirectory directory;
        rhi::GraphicsCaptureIdentity first;
        REQUIRE(rhi::RequestGraphicsCapture(device, directory.MakeRequest(), first) == rhi::GraphicsCaptureError::None);
        // A zero-size frame neither starts nor consumes the request.
        REQUIRE(rhi::SetFrameTarget(device, surface, {}) == rhi::DeviceStatus::Ready);
        REQUIRE(rhi::BeginFrame(device, surface) == rhi::DeviceStatus::Skipped);
        CHECK(GetReport(first).State == rhi::GraphicsCaptureState::Armed);
        CHECK(directory.GetEntries().count == 0);
        renderFrame(false);
        rhi::GraphicsCaptureReport report = GetReport(first);
        CAPTURE(report.Diagnostic.GetData());
        REQUIRE(report.State == rhi::GraphicsCaptureState::Complete);
        CHECK(report.Tool == rhi::GraphicsCaptureTool::Metal);
        CHECK(report.RequestedFrame == 1);
        CHECK(report.CapturedFrame == 2);
        CHECK(report.SkippedFrames == 1);
        CHECK(report.IsManifestPublished == true);
        CHECK(std::string_view{report.ToolVersion.GetData()}.starts_with("Metal ") == true);
        CHECK(std::string_view{report.ShaderSource.GetData()}.starts_with("generated MSL") == true);
        const std::string_view artifact{report.Artifact.GetData()};
        CHECK(artifact.ends_with(".gputrace") == true);
        NSString* bundle = directory.GetPath(report.Artifact.GetData());
        BOOL isDirectory = NO;
        REQUIRE([[NSFileManager defaultManager] fileExistsAtPath:bundle isDirectory:&isDirectory] == YES);
        CHECK(isDirectory == YES);
        CAPTURE(DescribeTrace(bundle).UTF8String);
        if (IsParavirtualLibraryTrace(bundle, deviceInfo.Adapter) == true)
        {
            WARN("Apple Paravirtual Metal trace contains only the library store, index and metadata. "
                 "Verify the frame, scope and shader on a physical Metal adapter.");
        }
        else
        {
            CHECK(DoesTraceContain(bundle, "Ludus/Frame") == true);
            CHECK(DoesTraceContain(bundle, CAPTURE_VIEW) == true);
            CHECK(DoesTraceContain(bundle, "fragmentMain") == true);
        }
        NSString* manifest = [NSString stringWithContentsOfFile:directory.GetPath(report.Manifest.GetData())
                                                       encoding:NSUTF8StringEncoding
                                                          error:nil];
        REQUIRE(manifest != nil);
        CHECK([manifest containsString:@"\"tool\": \"Metal\""] == YES);
        CHECK([manifest containsString:@"\"backend\": \"Metal\""] == YES);
        CHECK([manifest containsString:@"\"shaderSource\": \"generated MSL"] == YES);
        // Later frames are not captured, and a repeated request writes a second document.
        renderFrame(false);
        CHECK(directory.GetEntries().count == 2);
        rhi::GraphicsCaptureIdentity second;
        REQUIRE(rhi::RequestGraphicsCapture(device, directory.MakeRequest(), second) ==
                rhi::GraphicsCaptureError::None);
        CHECK(second.Request > first.Request);
        renderFrame(true);
        report = GetReport(second);
        REQUIRE(report.State == rhi::GraphicsCaptureState::Complete);
        CHECK(directory.GetEntries().count == 4);
        bundle = directory.GetPath(report.Artifact.GetData());
        CAPTURE(DescribeTrace(bundle).UTF8String);
        if (IsParavirtualLibraryTrace(bundle, deviceInfo.Adapter) == true)
        {
            WARN("Apple Paravirtual Metal trace contains only the library store, index and metadata. "
                 "Verify the pass, color and depth labels on a physical Metal adapter.");
        }
        else
        {
            CHECK(DoesTraceContain(bundle, CAPTURE_VIEW) == true);
            CHECK(DoesTraceContain(bundle, CAPTURE_PASS) == true);
            CHECK(DoesTraceContain(bundle, CAPTURE_TEXTURE) == true);
            CHECK(DoesTraceContain(bundle, CAPTURE_DEPTH) == true);
        }
        // Destroying the device with an armed request ends it without writing anything.
        rhi::GraphicsCaptureIdentity armed;
        REQUIRE(rhi::RequestGraphicsCapture(device, directory.MakeRequest(), armed) == rhi::GraphicsCaptureError::None);
        REQUIRE(rhi::Destroy(device, texture) == rhi::RasterStatus::Ready);
        REQUIRE(rhi::DestroyDevice(device) == rhi::DeviceStatus::Ready);
        report = GetReport(armed);
        CHECK(report.State == rhi::GraphicsCaptureState::Failed);
        CHECK(report.Error == rhi::GraphicsCaptureError::SessionEnded);
        CHECK(directory.GetEntries().count == 4);
    }
}

TEST_CASE("G4 Metal captures an external frame submitted on the session's device",
          "[rhi][macos][gpu][graphics-capture]")
{
    if (IsMetalCaptureEnabled() == false)
    {
        SKIP("Run with MTL_CAPTURE_ENABLED=1 (ctest: ludus_rhi_metal_capture_tests)");
    }
    @autoreleasepool
    {
        Guard guard;
        rhi::DeviceDescription description;
        description.Required.PortableRaster = true;
        rhi::DeviceHandle device;
        rhi::SurfaceHandle surface;
        REQUIRE(rhi::CreateDevice({},
                                  {
                                      .Width = CAPTURE_EXTENT,
                                      .Height = CAPTURE_EXTENT,
                                  },
                                  description,
                                  device,
                                  surface) == rhi::DeviceStatus::Ready);
        rhi::NativeDeviceLease lease;
        REQUIRE(rhi::AcquireNativeDevice(device, lease) == rhi::RasterStatus::Ready);
        rhi::NativeDeviceInfo native;
        REQUIRE(rhi::GetNativeDeviceInfo(lease, native) == rhi::RasterStatus::Ready);
        id<MTLDevice> metalDevice = (__bridge id<MTLDevice>)native.Identity.Device.GetObject();
        id<MTLCommandQueue> queue = (__bridge id<MTLCommandQueue>)native.Identity.CommandQueue.GetObject();
        REQUIRE(metalDevice != nil);
        REQUIRE(queue != nil);
        // The external renderer, as Qt Quick would be: its own command buffer on the shared device.
        constexpr NSUInteger BUFFER_BYTES = 256;
        id<MTLBuffer> buffer = [metalDevice newBufferWithLength:BUFFER_BYTES options:MTLResourceStorageModeShared];
        buffer.label = @"Editor/Compositor";
        const auto submitExternalWork = [&]() {
            id<MTLCommandBuffer> command = [queue commandBuffer];
            command.label = @"Qt Quick frame";
            id<MTLBlitCommandEncoder> encoder = [command blitCommandEncoder];
            [encoder fillBuffer:buffer range:NSMakeRange(0, BUFFER_BYTES) value:0x5A];
            [encoder endEncoding];
            [command commit];
            [command waitUntilCompleted];
            REQUIRE(command.status == MTLCommandBufferStatusCompleted);
        };

        const CaptureDirectory directory;
        rhi::GraphicsCaptureIdentity identity;
        REQUIRE(rhi::RequestExternalFrameCapture(device, directory.MakeRequest(), identity) ==
                rhi::GraphicsCaptureError::None);
        REQUIRE(rhi::BeginExternalCaptureFrame(device) == rhi::GraphicsCaptureError::None);
        CHECK(GetReport(identity).State == rhi::GraphicsCaptureState::Capturing);
        submitExternalWork();
        REQUIRE(rhi::EndExternalCaptureFrame(device, true) == rhi::GraphicsCaptureError::None);
        const rhi::GraphicsCaptureReport report = GetReport(identity);
        CAPTURE(report.Diagnostic.GetData());
        REQUIRE(report.State == rhi::GraphicsCaptureState::Complete);
        CHECK(report.CapturedFrame == 1);
        CHECK(report.IsManifestPublished == true);
        const std::string_view artifact{report.Artifact.GetData()};
        CHECK(artifact.ends_with(".gputrace") == true);
        NSString* manifest = [NSString stringWithContentsOfFile:directory.GetPath(report.Manifest.GetData())
                                                       encoding:NSUTF8StringEncoding
                                                          error:nil];
        REQUIRE(manifest != nil);
        CHECK([manifest containsString:@"\"captureScope\": \"external frame on the device\""] == YES);
        CHECK(directory.GetEntries().count == 2);
        REQUIRE(rhi::ReleaseNativeDevice(lease) == rhi::RasterStatus::Ready);
        REQUIRE(rhi::DestroyDevice(device) == rhi::DeviceStatus::Ready);
    }
}

TEST_CASE("G2 Metal discards the capture of a skipped Cocoa acquisition and stays armed",
          "[rhi][macos][cocoa][gpu][graphics-capture]")
{
    if (std::getenv("LUDUS_TEST_COCOA") == nullptr || IsMetalCaptureEnabled() == false)
    {
        SKIP("Set LUDUS_TEST_COCOA=1 and MTL_CAPTURE_ENABLED=1 with a WindowServer session");
    }
    @autoreleasepool
    {
        Guard guard;
        using namespace ludus::platform;
        WindowManager manager;
        REQUIRE(manager.Initialize({}));
        UniquePtr<Window> window;
        REQUIRE(manager.CreateWindow({ .Name = "Metal capture test", .Width = 160, .Height = 120 }, window));
        Guard connectionGuard;
        const auto native = window->GetNativeWindowInfo();
        NSWindow* nativeWindow = (__bridge NSWindow*)native.CocoaWindow;
        rhi::DeviceHandle device;
        rhi::SurfaceHandle surface;
        REQUIRE(rhi::CreateDevice({}, native, {}, device, surface) == rhi::DeviceStatus::Ready);
        REQUIRE(rhi::SetFrameTarget(device, surface, { .Width = native.Width, .Height = native.Height }) ==
                rhi::DeviceStatus::Ready);
        const CaptureDirectory directory;
        rhi::GraphicsCaptureIdentity identity;
        REQUIRE(rhi::RequestGraphicsCapture(device, directory.MakeRequest(), identity) ==
                rhi::GraphicsCaptureError::None);
        // A hidden window skips acquisition after the native capture started: the empty trace
        // is removed so the re-armed request can reuse its reserved name.
        [nativeWindow orderOut:nil];
        REQUIRE(rhi::BeginFrame(device, surface) == rhi::DeviceStatus::Skipped);
        rhi::GraphicsCaptureReport report = GetReport(identity);
        CHECK(report.State == rhi::GraphicsCaptureState::Armed);
        CHECK(report.SkippedFrames == 1);
        CHECK(report.IsArtifactPreserved == false);
        CHECK(directory.GetEntries().count == 0);
        [nativeWindow orderFront:nil];
        REQUIRE(rhi::BeginFrame(device, surface) == rhi::DeviceStatus::Ready);
        REQUIRE(rhi::EndFrame(device) == rhi::DeviceStatus::Ready);
        report = GetReport(identity);
        CAPTURE(report.Diagnostic.GetData());
        CHECK(report.State == rhi::GraphicsCaptureState::Complete);
        CHECK(directory.GetEntries().count == 2);
        REQUIRE(rhi::DestroyDevice(device) == rhi::DeviceStatus::Ready);
    }
}
