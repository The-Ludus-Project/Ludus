// Include the public API before Volk to catch native-handle namespace mistakes.
#include <ludus/foundation/base/core.h>
#include <ludus/foundation/base/pointer.hpp>
#include <ludus/foundation/logging/log_format.hpp>
#include <ludus/graphics/rhi/device.h>
#include <ludus/graphics/rhi/gpu_scope.h>
#include <ludus/graphics/rhi/graph.h>
#include <ludus/graphics/rhi/lifetime.h>
#include <ludus/graphics/rhi/native_interop.h>
#include <ludus/graphics/rhi/rhi.h>
#include <ludus/platform/base/window.h>
#include <ludus/platform/native_window.h>

#include <cstdlib>
#include <initializer_list>
#include <string_view>
#include <type_traits>

#include <catch2/catch_test_macros.hpp>
#include <volk.h>

#include "internal/device_fault_vulkan.h"
#include "internal/vulkan_diagnostics.h"

using namespace ludus;

static_assert(std::is_same_v<decltype(graphics::rhi::WindowInfo::Display), ::wl_display*>);
static_assert(std::is_same_v<decltype(graphics::rhi::WindowInfo::Surface), ::wl_surface*>);

TEST_CASE("VkResult keeps its signed code in logging and assertions", "[rhi][diagnostics]")
{
    const VkResult results[] = {VK_SUCCESS,
                                VK_TIMEOUT,
                                VK_SUBOPTIMAL_KHR,
                                VK_ERROR_DEVICE_LOST,
                                VK_ERROR_OUT_OF_DATE_KHR,
                                static_cast<VkResult>(-123456)};
    for (const VkResult result : results)
    {
        const auto diagnostic = foundation::diagnostics::detail::MakeDiagnosticArg(result);
        REQUIRE(diagnostic.Kind == foundation::diagnostics::detail::DiagnosticArgKind::Signed);
        CHECK(diagnostic.Value.Signed == static_cast<foundation::int32>(result));

        const foundation::logging::FormatArg logArg(result);
        REQUIRE(logArg.Tag == foundation::logging::ArgTag::I64);
        CHECK(logArg.I == diagnostic.Value.Signed);

        // Exercise argument packing through the public macro as well. The
        // condition succeeds so this must not invoke the failure handler.
        CHECK(LUDUS_CHECK_F(true, "Vulkan result: {}", result));
    }
}

TEST_CASE("Frames require a ready RHI session", "[rhi]")
{
    graphics::rhi::Shutdown();
    CHECK(graphics::rhi::BeginFrameStatus() == graphics::rhi::FrameStatus::NotReady);
    CHECK(graphics::rhi::EndFrameStatus() == graphics::rhi::FrameStatus::NotReady);
}

#if defined(LUDUS_RHI_DEVICE_FAULT_DIAGNOSTICS) && (defined(LUDUS_BUILD_DEBUG) || defined(LUDUS_BUILD_DEVELOPMENT))
namespace
{
namespace rhi = graphics::rhi;
using namespace foundation;
PFN_vkQueueSubmit gOriginalSubmitOrNull = nullptr;

VKAPI_ATTR VkResult VKAPI_CALL SubmitThenReportDeviceLoss(VkQueue queue,
                                                          uint32 count,
                                                          const VkSubmitInfo* submissionsOrNull,
                                                          VkFence fence) noexcept
{
    // Run and drain the real work, then inject only the return status. This
    // exercises the production mapped marker without hanging or resetting a GPU.
    LUDUS_REQUIRE(gOriginalSubmitOrNull != nullptr);
    vkQueueSubmit = gOriginalSubmitOrNull;
    gOriginalSubmitOrNull = nullptr;
    const VkResult result = vkQueueSubmit(queue, count, submissionsOrNull, fence);
    if (result != VK_SUCCESS)
    {
        return result;
    }
    const VkResult idle = vkQueueWaitIdle(queue);
    return idle == VK_SUCCESS ? VK_ERROR_DEVICE_LOST : idle;
}
} // namespace

TEST_CASE("Vulkan fault markers resolve the observed pass within a label run", "[rhi][gpu-fault]")
{
    rhi::backend::VulkanPassMarker marker;
    uint32 word = 1;
    marker.MappedOrNull = &word;
    marker.RunCount = 2;
    marker.Runs[0].Label.Text[0] = 'A';
    marker.Runs[0].LastPass = rhi::backend::MAX_VULKAN_FAULT_LABEL_RUNS + 1;
    marker.Runs[1].Label.Text[0] = 'B';
    marker.Runs[1].LastPass = marker.Runs[0].LastPass + 1;
    marker.Count = marker.Runs[1].LastPass;
    rhi::GpuDebugName label;
    CHECK(rhi::backend::ReadVulkanPassMarker(marker, label) == 0);
    marker.Submission = 1;
    CHECK(rhi::backend::ReadVulkanPassMarker(marker, label) == word);
    CHECK(label.Text[0] == 'A');
    word = marker.Runs[0].LastPass;
    CHECK(rhi::backend::ReadVulkanPassMarker(marker, label) == word);
    CHECK(label.Text[0] == 'A');
    ++word;
    CHECK(rhi::backend::ReadVulkanPassMarker(marker, label) == word);
    CHECK(label.Text[0] == 'B');
    ++word;
    CHECK(rhi::backend::ReadVulkanPassMarker(marker, label) == 0);
    rhi::backend::ResetVulkanPassMarker(marker);
    CHECK(word == 0);
    CHECK(marker.RunCount == 0);
    CHECK(marker.Count == 0);
    CHECK(marker.Submission == 0);
}

TEST_CASE("Vulkan publishes the last pass marker before teardown and clears it on recreation", "[rhi][gpu-fault]")
{
    struct SessionCleanup final
    {
        ~SessionCleanup()
        {
            if (gOriginalSubmitOrNull != nullptr)
            {
                vkQueueSubmit = gOriginalSubmitOrNull;
                gOriginalSubmitOrNull = nullptr;
            }
            rhi::Shutdown();
        }
    };
    const SessionCleanup cleanup;
    constexpr uint32 EXTENT = 16;
    rhi::DeviceHandle device;
    rhi::SurfaceHandle surface;
    const rhi::WindowInfo window{ .Width = EXTENT, .Height = EXTENT };
    rhi::StartupInfo failure;
    const rhi::DeviceStatus started = rhi::CreateDevice({}, window, {}, device, surface, &failure);
    // A host without a Vulkan driver fails instance creation (VK_ERROR_INCOMPATIBLE_DRIVER) before any adapter
    // is enumerated, so both errors mean no device to observe.
    if (started != rhi::DeviceStatus::Ready && (failure.Error == rhi::StartupError::AdapterUnavailable ||
                                                failure.Error == rhi::StartupError::InstanceUnavailable))
    {
        SKIP("[capability-unavailable:gpu-fault-diagnostics] No headless Vulkan adapter available");
    }
    REQUIRE(started == rhi::DeviceStatus::Ready);
    rhi::NativeDeviceLease lease;
    REQUIRE(rhi::AcquireNativeDevice(device, lease) == rhi::RasterStatus::Ready);
    rhi::NativeDeviceInfo native;
    REQUIRE(rhi::GetNativeDeviceInfo(lease, native) == rhi::RasterStatus::Ready);
    const VkDevice logical = static_cast<VkDevice>(native.Identity.Device.GetObject());
    const bool hasNativeFaultQuery = vkGetDeviceProcAddr(logical, "vkGetDeviceFaultInfoEXT") != nullptr;
    REQUIRE(rhi::ReleaseNativeDevice(lease) == rhi::RasterStatus::Ready);
    if (hasNativeFaultQuery == true)
    {
        SKIP("Marker fallback requires a device with no enabled native fault query");
    }

    rhi::TextureHandle target;
    REQUIRE(rhi::CreateTexture(device, { .Width = EXTENT, .Height = EXTENT, .Attachment = true }, {}, target) ==
            rhi::RasterStatus::Ready);
    rhi::GpuScopeDescription first;
    rhi::GpuScopeDescription second;
    constexpr char LAST_PASS[] = "World/Lighting";
    REQUIRE(rhi::MakeGpuScope(1, {"World/Geometry", sizeof("World/Geometry") - 1}, first) == true);
    REQUIRE(rhi::MakeGpuScope(2, {LAST_PASS, sizeof(LAST_PASS) - 1}, second) == true);
    REQUIRE(rhi::BeginFrame(device, surface) == rhi::DeviceStatus::Ready);
    // Like the Light Transformer encoder, repeat one label beyond the entire label
    // table. The following graph pass must still be observable after submission.
    for (uint32 pass = 0; pass <= rhi::backend::MAX_VULKAN_FAULT_LABEL_RUNS; ++pass)
    {
        const rhi::GpuScope scope(device, first);
        REQUIRE(rhi::BeginRasterPass(device, { .Color = target }) == rhi::RasterStatus::Ready);
    }
    {
        const rhi::GpuScope scope(device, second);
        REQUIRE(rhi::BeginRasterPass(device, { .Color = target }) == rhi::RasterStatus::Ready);
    }
    rhi::GpuFaultPass diagnostic;
    CHECK(rhi::GetGpuFaultPass(device, diagnostic) == false);
    gOriginalSubmitOrNull = vkQueueSubmit;
    vkQueueSubmit = SubmitThenReportDeviceLoss;
    REQUIRE(rhi::EndFrame(device) == rhi::DeviceStatus::DeviceLost);
    REQUIRE(rhi::GetGpuFaultPass(device, diagnostic) == true);
    CHECK(diagnostic.IsApproximate == true);
    CHECK(std::string_view{diagnostic.Name.Text.GetData()} == LAST_PASS);
    REQUIRE(rhi::DestroyDevice(device) == rhi::DeviceStatus::Ready);

    device = {};
    surface = {};
    REQUIRE(rhi::CreateDevice({}, window, {}, device, surface) == rhi::DeviceStatus::Ready);
    CHECK(rhi::GetGpuFaultPass(device, diagnostic) == false);
    CHECK(std::string_view{diagnostic.Name.Text.GetData()} == LAST_PASS);
    REQUIRE(rhi::BeginFrame(device, surface) == rhi::DeviceStatus::Ready);
    REQUIRE(rhi::EndFrame(device) == rhi::DeviceStatus::Ready);
    REQUIRE(rhi::DestroyDevice(device) == rhi::DeviceStatus::Ready);
}
#endif

#if defined(VK_USE_PLATFORM_WAYLAND_KHR)
namespace
{
namespace rhi = graphics::rhi;

platform::WindowManager& GetWaylandWindowManager()
{
    // Platform owns one Wayland registry for the process, including across Catch2 sections.
    static platform::WindowManager manager = [] {
        platform::WindowManager windowManager;
        REQUIRE(windowManager.Initialize({}) == true);
        return windowManager;
    }();
    return manager;
}

struct ShutdownGuard final
{
    ~ShutdownGuard()
    {
        rhi::Shutdown();
    }
};

struct DeviceGuard final
{
    rhi::DeviceHandle Device;
    ~DeviceGuard()
    {
        static_cast<void>(rhi::DestroyDevice(Device));
    }
};

PFN_vkCreateDevice gCreateDeviceOrNull = nullptr;
VkBool32 gHasTimelineSemaphore = VK_FALSE;

VKAPI_ATTR VkResult VKAPI_CALL EnableTimelineSemaphore(VkPhysicalDevice physical,
                                                       const VkDeviceCreateInfo* create,
                                                       const VkAllocationCallbacks* allocatorOrNull,
                                                       VkDevice* outDevice) noexcept
{
    LUDUS_REQUIRE(gCreateDeviceOrNull != nullptr);
    VkPhysicalDeviceProperties properties{};
    vkGetPhysicalDeviceProperties(physical, &properties);
    VkPhysicalDeviceTimelineSemaphoreFeatures timeline{};
    timeline.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_FEATURES;
    if (properties.apiVersion >= VK_API_VERSION_1_2)
    {
        VkPhysicalDeviceFeatures2 features{};
        features.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
        features.pNext = &timeline;
        vkGetPhysicalDeviceFeatures2(physical, &features);
    }
    gHasTimelineSemaphore = timeline.timelineSemaphore;
    VkDeviceCreateInfo enabled = *create;
    if (gHasTimelineSemaphore == VK_TRUE)
    {
        timeline.pNext = const_cast<void*>(create->pNext);
        enabled.pNext = &timeline;
    }
    return gCreateDeviceOrNull(physical, &enabled, allocatorOrNull, outDevice);
}
rhi::DeviceStatus CreateTimelineDevice(const platform::NativeWindowInfo& window,
                                       rhi::DeviceHandle& outDevice,
                                       rhi::SurfaceHandle& outSurface)
{
    // Keep Volk's shared instance loaded while creating the Wayland device. Enable
    // the optional timeline feature only for the test's second device.
    DeviceGuard headless;
    rhi::SurfaceHandle surface;
    REQUIRE(rhi::CreateDevice({}, {}, {}, headless.Device, surface) == rhi::DeviceStatus::Ready);
    gHasTimelineSemaphore = VK_FALSE;
    gCreateDeviceOrNull = vkCreateDevice;
    vkCreateDevice = EnableTimelineSemaphore;
    const rhi::DeviceStatus status = rhi::CreateDevice({}, window, {}, outDevice, outSurface);
    vkCreateDevice = gCreateDeviceOrNull;
    gCreateDeviceOrNull = nullptr;
    return status;
}

// Volk dispatch is restored before releasing the device lease, including on assertion failure.
struct OffscreenProbe final
{
    rhi::NativeDeviceLease Lease;
    VkDevice Device = VK_NULL_HANDLE;
    VkSemaphore Gate = VK_NULL_HANDLE;
    VkFence LastWaitedFence = VK_NULL_HANDLE;
    VkFence FirstFrameFence = VK_NULL_HANDLE;
    foundation::uint32 AcquireCalls = 0;
    foundation::uint32 GatedSubmissions = 0;
    bool IsDrawableAvailable = false;
    bool IsGateReleased = false;
    bool HasWaitedForFirstFrame = false;
    PFN_vkQueueSubmit QueueSubmit = vkQueueSubmit;
    PFN_vkWaitForFences WaitForFences = vkWaitForFences;
    PFN_vkAcquireNextImageKHR AcquireImage = vkAcquireNextImageKHR;

    void Install(rhi::DeviceHandle device);
    VkResult ReleaseGate() noexcept;
    ~OffscreenProbe();
};
OffscreenProbe* gOffscreenProbeOrNull = nullptr;

VKAPI_ATTR VkResult VKAPI_CALL GateOffscreenSubmission(VkQueue queue,
                                                       foundation::uint32 count,
                                                       const VkSubmitInfo* submissionsOrNull,
                                                       VkFence fence) noexcept
{
    LUDUS_REQUIRE(gOffscreenProbeOrNull != nullptr);
    OffscreenProbe& probe = *gOffscreenProbeOrNull;
    if (probe.IsDrawableAvailable == true)
    {
        return probe.QueueSubmit(queue, count, submissionsOrNull, fence);
    }
    // The RHI must submit each offscreen frame without drawable semaphores.
    if (count != 1 || submissionsOrNull == nullptr || submissionsOrNull[0].waitSemaphoreCount != 0 ||
        submissionsOrNull[0].signalSemaphoreCount != 0 || submissionsOrNull[0].pNext != nullptr)
    {
        return VK_ERROR_INITIALIZATION_FAILED;
    }
    ++probe.GatedSubmissions;
    // Thanks to Khronos, "Timeline semaphore", Vulkan Samples. A timeline wait
    // can be queued before the host signals it, keeping both frame fences pending.
    // https://docs.vulkan.org/samples/latest/samples/extensions/timeline_semaphore/README.html
    const foundation::uint64 value = 1;
    const VkTimelineSemaphoreSubmitInfo timeline
    {
        .sType = VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO,
        .pNext = nullptr,
        .waitSemaphoreValueCount = 1,
        .pWaitSemaphoreValues = &value,
        .signalSemaphoreValueCount = 0,
        .pSignalSemaphoreValues = nullptr,
    };
    const VkPipelineStageFlags stage = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
    VkSubmitInfo gated = submissionsOrNull[0];
    gated.pNext = &timeline;
    gated.waitSemaphoreCount = 1;
    gated.pWaitSemaphores = &probe.Gate;
    gated.pWaitDstStageMask = &stage;
    return probe.QueueSubmit(queue, 1, &gated, fence);
}
VKAPI_ATTR VkResult VKAPI_CALL WaitForOffscreenFrameFence(VkDevice device,
                                                          foundation::uint32 count,
                                                          const VkFence* fences,
                                                          VkBool32 shouldWaitAll,
                                                          foundation::uint64 timeout) noexcept
{
    LUDUS_REQUIRE(gOffscreenProbeOrNull != nullptr);
    OffscreenProbe& probe = *gOffscreenProbeOrNull;
    if (count == 1)
    {
        probe.LastWaitedFence = fences[0];
    }
    if (probe.IsDrawableAvailable == true && probe.IsGateReleased == false)
    {
        const bool isWaitingForFirstFrame =
            count == 1 && fences[0] == probe.FirstFrameFence && vkGetFenceStatus(device, fences[0]) == VK_NOT_READY;
        const VkResult released = probe.ReleaseGate();
        if (released != VK_SUCCESS)
        {
            return released;
        }
        const VkResult waited = probe.WaitForFences(device, count, fences, shouldWaitAll, timeout);
        probe.HasWaitedForFirstFrame = isWaitingForFirstFrame == true && waited == VK_SUCCESS;
        return waited;
    }
    return probe.WaitForFences(device, count, fences, shouldWaitAll, timeout);
}
VKAPI_ATTR VkResult VKAPI_CALL AcquireRestoredImage(VkDevice device,
                                                    VkSwapchainKHR swapchain,
                                                    foundation::uint64 timeout,
                                                    VkSemaphore semaphore,
                                                    VkFence fence,
                                                    foundation::uint32* outImage) noexcept
{
    LUDUS_REQUIRE(gOffscreenProbeOrNull != nullptr);
    OffscreenProbe& probe = *gOffscreenProbeOrNull;
    ++probe.AcquireCalls;
    if (probe.IsDrawableAvailable == false || probe.HasWaitedForFirstFrame == false)
    {
        return VK_ERROR_OUT_OF_DATE_KHR;
    }
    return probe.AcquireImage(device, swapchain, timeout, semaphore, fence, outImage);
}
void OffscreenProbe::Install(rhi::DeviceHandle device)
{
    REQUIRE(rhi::AcquireNativeDevice(device, Lease) == rhi::RasterStatus::Ready);
    rhi::NativeDeviceInfo native;
    REQUIRE(rhi::GetNativeDeviceInfo(Lease, native) == rhi::RasterStatus::Ready);
    Device = static_cast<VkDevice>(native.Identity.Device.GetObject());
    const VkSemaphoreTypeCreateInfo type
    {
        .sType = VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO,
        .pNext = nullptr,
        .semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE,
        .initialValue = 0,
    };
    const VkSemaphoreCreateInfo semaphore
    {
        .sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO,
        .pNext = &type,
        .flags = 0,
    };
    REQUIRE(vkCreateSemaphore(Device, &semaphore, nullptr, &Gate) == VK_SUCCESS);
    gOffscreenProbeOrNull = this;
    vkQueueSubmit = GateOffscreenSubmission;
    vkWaitForFences = WaitForOffscreenFrameFence;
    vkAcquireNextImageKHR = AcquireRestoredImage;
}
VkResult OffscreenProbe::ReleaseGate() noexcept
{
    if (IsGateReleased == true)
    {
        return VK_SUCCESS;
    }
    const VkSemaphoreSignalInfo signal
    {
        .sType = VK_STRUCTURE_TYPE_SEMAPHORE_SIGNAL_INFO,
        .pNext = nullptr,
        .semaphore = Gate,
        .value = 1,
    };
    const VkResult result = vkSignalSemaphore(Device, &signal);
    IsGateReleased = result == VK_SUCCESS;
    return result;
}
OffscreenProbe::~OffscreenProbe()
{
    if (gOffscreenProbeOrNull == this)
    {
        vkAcquireNextImageKHR = AcquireImage;
        vkWaitForFences = WaitForFences;
        vkQueueSubmit = QueueSubmit;
        gOffscreenProbeOrNull = nullptr;
    }
    if (Gate != VK_NULL_HANDLE)
    {
        static_cast<void>(ReleaseGate());
        static_cast<void>(vkDeviceWaitIdle(Device));
        vkDestroySemaphore(Device, Gate, nullptr);
    }
    static_cast<void>(rhi::ReleaseNativeDevice(Lease));
}

VKAPI_ATTR VkResult VKAPI_CALL
LoseOnAcquire(VkDevice, VkSwapchainKHR, foundation::uint64, VkSemaphore, VkFence, foundation::uint32*) noexcept
{
    return VK_ERROR_SURFACE_LOST_KHR;
}

PFN_vkQueuePresentKHR presentOrNull = nullptr;

VKAPI_ATTR VkResult VKAPI_CALL LoseOnPresent(VkQueue queue, const VkPresentInfoKHR* present) noexcept
{
    // Thanks to Khronos Group's Vulkan Specification, vkQueuePresentKHR:
    // https://docs.vulkan.org/refpages/latest/refpages/source/vkQueuePresentKHR.html
    // A surface-lost result still enqueues the wait. Keep the real present and its fence
    // in flight and change only the result observed by the RHI.
    LUDUS_REQUIRE(presentOrNull != nullptr);
    const VkResult result = presentOrNull(queue, present);
    return result == VK_SUCCESS || result == VK_SUBOPTIMAL_KHR ? VK_ERROR_SURFACE_LOST_KHR : result;
}
} // namespace
#endif

TEST_CASE("Wayland surface and device lifecycle", "[rhi][wayland]")
{
    // Opt in on hosts with a running compositor and an eligible Vulkan GPU.
    if (std::getenv("LUDUS_TEST_WAYLAND") == nullptr)
    {
        SKIP("Set LUDUS_TEST_WAYLAND=1 to exercise the live Wayland/Vulkan lifecycle.");
    }
#if defined(VK_USE_PLATFORM_WAYLAND_KHR)
    platform::WindowManager& manager = GetWaylandWindowManager();
    foundation::UniquePtr<platform::Window> window;
    // Destroy Vulkan objects before the platform window even on assertion failure.
    const ShutdownGuard guard;

    REQUIRE(manager.CreateWindow({ .Name = "Ludus Wayland lifecycle test" }, window));
    const platform::NativeWindowInfo native = window->GetNativeWindowInfo();
    REQUIRE(native.System == platform::WindowSystem::Wayland);
    CHECK(rhi::Start({}, { .System = platform::WindowSystem::WebCanvas }) == rhi::StartStatus::Failed);
    CHECK(rhi::GetStartup().Error == rhi::StartupError::InvalidWindow);
    rhi::Shutdown();
    platform::NativeWindowInfo invalid = native;
    invalid.Surface = nullptr;
    CHECK(rhi::Start({}, invalid) == rhi::StartStatus::Failed);
    CHECK(rhi::GetStartup().Error == rhi::StartupError::InvalidWindow);
    rhi::Shutdown();
    for (int iteration = 0; iteration < 2; ++iteration)
    {
        REQUIRE(rhi::Start({ .Name = "Wayland lifecycle test" }, native) == rhi::StartStatus::Ready);
        REQUIRE(rhi::GetStartup().State == rhi::StartupState::Ready);
        CHECK(vkCreateWaylandSurfaceKHR != nullptr);
        CHECK(rhi::Start({}, native) == rhi::StartStatus::Busy);
        rhi::Shutdown();
        rhi::Shutdown();
    }
#else
    SKIP("Wayland was disabled at build time.");
#endif
}

#if defined(VK_USE_PLATFORM_WAYLAND_KHR)
TEST_CASE("Wayland swapchain resumes after a zero-sized frame target", "[rhi][wayland][surface][resize]")
{
    if (std::getenv("LUDUS_TEST_WAYLAND") == nullptr)
    {
        SKIP("Set LUDUS_TEST_WAYLAND=1 to run with a Wayland compositor.");
    }
    platform::WindowManager& manager = GetWaylandWindowManager();
    foundation::UniquePtr<platform::Window> window;
    const ShutdownGuard guard;
    REQUIRE(manager.CreateWindow({ .Name = "Wayland resume", .Width = 641, .Height = 481 }, window));
    const platform::NativeWindowInfo native = window->GetNativeWindowInfo();
    rhi::DeviceHandle device;
    rhi::SurfaceHandle surface;
    REQUIRE(rhi::CreateDevice({}, native, {}, device, surface) == rhi::DeviceStatus::Ready);
    REQUIRE(rhi::SetFrameTarget(device, surface, { .Width = native.Width, .Height = native.Height }) ==
            rhi::DeviceStatus::Ready);
    REQUIRE(rhi::BeginFrame(device, surface) == rhi::DeviceStatus::Ready);
    REQUIRE(rhi::EndFrame(device) == rhi::DeviceStatus::Ready);
    REQUIRE(rhi::SetFrameTarget(device, surface, { .Width = 0, .Height = 0 }) == rhi::DeviceStatus::Ready);
    CHECK(rhi::BeginFrame(device, surface) == rhi::DeviceStatus::Skipped);

    REQUIRE(window->HandleEvent({}));
    const platform::NativeWindowInfo restored = window->GetNativeWindowInfo();
    REQUIRE(rhi::SetFrameTarget(device, surface, { .Width = restored.Width, .Height = restored.Height }) ==
            rhi::DeviceStatus::Ready);
    REQUIRE(rhi::BeginFrame(device, surface) == rhi::DeviceStatus::Ready);
    rhi::FrameInfo frame;
    REQUIRE(rhi::GetFrameInfo(device, surface, frame) == rhi::DeviceStatus::Ready);
    CHECK(frame.Width == restored.Width);
    CHECK(frame.Height == restored.Height);
    REQUIRE(rhi::EndFrame(device) == rhi::DeviceStatus::Ready);
    REQUIRE(rhi::DestroyDevice(device) == rhi::DeviceStatus::Ready);
}

TEST_CASE("Vulkan offscreen frames reuse the Wayland frame slots before presentation resumes",
          "[rhi][wayland][surface][offscreen]")
{
    if (std::getenv("LUDUS_TEST_WAYLAND") == nullptr)
    {
        SKIP("Set LUDUS_TEST_WAYLAND=1 to exercise Vulkan presentation on a running Wayland compositor.");
    }
    platform::WindowManager& manager = GetWaylandWindowManager();
    foundation::UniquePtr<platform::Window> window;
    REQUIRE(manager.CreateWindow({ .Name = "Wayland offscreen frame slots" }, window) == true);
    const platform::NativeWindowInfo native = window->GetNativeWindowInfo();
    DeviceGuard owner;
    rhi::SurfaceHandle surface;
    REQUIRE(CreateTimelineDevice(native, owner.Device, surface) == rhi::DeviceStatus::Ready);
    if (gHasTimelineSemaphore == VK_FALSE)
    {
        SKIP("Vulkan 1.2 timeline semaphores are required to hold both frame slots pending.");
    }
    const rhi::DeviceHandle device = owner.Device;
    OffscreenProbe probe;
    probe.Install(device);

    REQUIRE(rhi::SetFrameTarget(device, surface, { .ShouldPresentToSurface = false }) == rhi::DeviceStatus::Ready);
    CHECK(rhi::BeginFrame(device, surface) == rhi::DeviceStatus::Skipped);
    REQUIRE(rhi::SetFrameTarget(device, surface, { .Width = 2, .Height = 1, .ShouldPresentToSurface = false }) ==
            rhi::DeviceStatus::Ready);
    rhi::SubmissionToken first;
    rhi::SubmissionToken second;
    REQUIRE(rhi::BeginFrame(device, surface) == rhi::DeviceStatus::Ready);
    probe.FirstFrameFence = probe.LastWaitedFence;
    REQUIRE(probe.FirstFrameFence != VK_NULL_HANDLE);
    REQUIRE(rhi::EndFrame(device, first) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::BeginFrame(device, surface) == rhi::DeviceStatus::Ready);
    CHECK(probe.LastWaitedFence != probe.FirstFrameFence);
    REQUIRE(rhi::EndFrame(device, second) == rhi::RasterStatus::Ready);

    CHECK(rhi::GetStatus(device, first) == rhi::RasterStatus::Pending);
    CHECK(rhi::GetStatus(device, second) == rhi::RasterStatus::Pending);
    CHECK(probe.GatedSubmissions == 2);
    CHECK(probe.AcquireCalls == 0);
    rhi::SurfaceInfo info;
    REQUIRE(rhi::GetSurfaceInfo(device, surface, info) == rhi::DeviceStatus::Ready);
    CHECK(info.SubmittedFrames == 2);
    CHECK(info.RenderedFrames == 0);
    CHECK(info.PresentedFrames == 0);

    probe.IsDrawableAvailable = true;
    REQUIRE(rhi::SetFrameTarget(device, surface, { .Width = native.Width, .Height = native.Height }) ==
            rhi::DeviceStatus::Ready);
    REQUIRE(rhi::BeginFrame(device, surface) == rhi::DeviceStatus::Ready);
    CHECK(probe.HasWaitedForFirstFrame == true);
    CHECK(probe.AcquireCalls == 1);
    CHECK(rhi::GetStatus(device, first) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::EndFrame(device) == rhi::DeviceStatus::Ready);
    REQUIRE(vkDeviceWaitIdle(probe.Device) == VK_SUCCESS);
    CHECK(rhi::GetStatus(device, second) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::GetSurfaceInfo(device, surface, info) == rhi::DeviceStatus::Ready);
    CHECK(info.SubmittedFrames == 3);
    CHECK(info.RenderedFrames == 3);
    CHECK(info.PresentedFrames == 1);
}

TEST_CASE("R14b losing a Vulkan Wayland surface preserves the other swapchain", "[rhi][wayland][surface]")
{
    if (std::getenv("LUDUS_TEST_WAYLAND") == nullptr)
    {
        SKIP("Set LUDUS_TEST_WAYLAND=1 to exercise Vulkan presentation on a running Wayland compositor.");
    }

    platform::WindowManager& manager = GetWaylandWindowManager();
    foundation::UniquePtr<platform::Window> primaryWindow;
    foundation::UniquePtr<platform::Window> secondWindow;
    const ShutdownGuard guard;

    REQUIRE(manager.CreateWindow({ .Name = "R14b Wayland primary" }, primaryWindow));
    REQUIRE(manager.CreateWindow({ .Name = "R14b Wayland second" }, secondWindow));
    const platform::NativeWindowInfo primaryTarget = primaryWindow->GetNativeWindowInfo();
    const platform::NativeWindowInfo secondTarget = secondWindow->GetNativeWindowInfo();
    REQUIRE(primaryTarget.System == platform::WindowSystem::Wayland);
    REQUIRE(secondTarget.System == platform::WindowSystem::Wayland);

    rhi::DeviceHandle device;
    rhi::SurfaceHandle primary;
    REQUIRE(rhi::CreateDevice({}, primaryTarget, {}, device, primary) == rhi::DeviceStatus::Ready);
    REQUIRE(rhi::SetFrameTarget(device, primary, { .Width = primaryTarget.Width, .Height = primaryTarget.Height }) ==
            rhi::DeviceStatus::Ready);
    rhi::SurfaceHandle second;
    REQUIRE(rhi::CreateSurface(device, secondTarget, second) == rhi::DeviceStatus::Ready);

    REQUIRE(rhi::BeginFrame(device, primary) == rhi::DeviceStatus::Ready);
    REQUIRE(rhi::EndFrame(device) == rhi::DeviceStatus::Ready);
    REQUIRE(rhi::BeginFrame(device, second) == rhi::DeviceStatus::Ready);
    REQUIRE(rhi::EndFrame(device) == rhi::DeviceStatus::Ready);

    foundation::uint64 submittedFrames = 1;
    SECTION("Acquisition fails before submission")
    {
        const PFN_vkAcquireNextImageKHR acquire = vkAcquireNextImageKHR;
        vkAcquireNextImageKHR = LoseOnAcquire;
        const rhi::DeviceStatus status = rhi::BeginFrame(device, second);
        vkAcquireNextImageKHR = acquire;
        REQUIRE(status == rhi::DeviceStatus::SurfaceLost);
    }
    SECTION("Presentation fails after submission")
    {
        REQUIRE(rhi::BeginFrame(device, second) == rhi::DeviceStatus::Ready);
        presentOrNull = vkQueuePresentKHR;
        vkQueuePresentKHR = LoseOnPresent;
        const rhi::DeviceStatus status = rhi::EndFrame(device);
        vkQueuePresentKHR = presentOrNull;
        presentOrNull = nullptr;
        REQUIRE(status == rhi::DeviceStatus::Ready);
        ++submittedFrames;
    }

    rhi::SurfaceInfo info;
    REQUIRE(rhi::GetSurfaceInfo(device, second, info) == rhi::DeviceStatus::Ready);
    CHECK(info.State == rhi::SurfaceState::Lost);
    CHECK(info.SubmittedFrames == submittedFrames);
    CHECK(info.RenderedFrames == submittedFrames);
    CHECK(info.PresentedFrames == 1);
    CHECK(rhi::BeginFrame(device, second) == rhi::DeviceStatus::SurfaceLost);

    rhi::DeviceInfo deviceInfo;
    REQUIRE(rhi::GetDeviceInfo(device, deviceInfo) == rhi::DeviceStatus::Ready);
    REQUIRE(rhi::GetSurfaceInfo(device, primary, info) == rhi::DeviceStatus::Ready);
    CHECK(info.State == rhi::SurfaceState::Ready);
    CHECK(info.SubmittedFrames == 1);
    CHECK(info.RenderedFrames == 1);
    CHECK(info.PresentedFrames == 1);
    REQUIRE(rhi::BeginFrame(device, primary) == rhi::DeviceStatus::Ready);
    REQUIRE(rhi::EndFrame(device) == rhi::DeviceStatus::Ready);
    REQUIRE(rhi::GetSurfaceInfo(device, primary, info) == rhi::DeviceStatus::Ready);
    CHECK(info.SubmittedFrames == 2);
    CHECK(info.PresentedFrames == 2);

    const rhi::SurfaceHandle stale = second;
    REQUIRE(rhi::DestroySurface(device, second) == rhi::DeviceStatus::Ready);
    REQUIRE(rhi::CreateSurface(device, secondTarget, second) == rhi::DeviceStatus::Ready);
    CHECK(rhi::BeginFrame(device, stale) == rhi::DeviceStatus::InvalidHandle);
    REQUIRE(rhi::GetSurfaceInfo(device, second, info) == rhi::DeviceStatus::Ready);
    CHECK(info.SubmittedFrames == 0);
    CHECK(info.RenderedFrames == 0);
    CHECK(info.PresentedFrames == 0);
    REQUIRE(rhi::BeginFrame(device, second) == rhi::DeviceStatus::Ready);
    REQUIRE(rhi::EndFrame(device) == rhi::DeviceStatus::Ready);
    REQUIRE(rhi::GetSurfaceInfo(device, second, info) == rhi::DeviceStatus::Ready);
    CHECK(info.SubmittedFrames == 1);
    CHECK(info.PresentedFrames == 1);
    REQUIRE(rhi::DestroyDevice(device) == rhi::DeviceStatus::Ready);
}
#endif

TEST_CASE("Native startup rejects invalid windows without loading a GPU", "[rhi][lifecycle]")
{
    graphics::rhi::Shutdown();
    CHECK(graphics::rhi::Start({}, { .System = platform::WindowSystem::WebCanvas }) ==
          graphics::rhi::StartStatus::Failed);
    CHECK(graphics::rhi::GetStartup().State == graphics::rhi::StartupState::Failed);
    CHECK(graphics::rhi::GetStartup().Error == graphics::rhi::StartupError::InvalidWindow);
    CHECK(graphics::rhi::BeginFrameStatus() == graphics::rhi::FrameStatus::NotReady);
    graphics::rhi::Shutdown();
}

TEST_CASE("Native startup rejects forced browser policies explicitly", "[rhi][capabilities]")
{
    for (const auto selection : {graphics::rhi::BackendSelection::WebGPU, graphics::rhi::BackendSelection::WebGL2})
    {
        graphics::rhi::Shutdown();
        CHECK(graphics::rhi::Start({}, {}, selection) == graphics::rhi::StartStatus::Failed);
        CHECK(graphics::rhi::GetStartup().Error == graphics::rhi::StartupError::BackendUnavailable);
        CHECK(graphics::rhi::GetStartup().Capabilities.MaxFrameDimension2D == 0);
    }
    graphics::rhi::Shutdown();
}
