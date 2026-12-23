#include "internal/measurement.h"
#include "internal/presentation_vulkan.h"

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/time/time.hpp>

#include <catch2/catch_test_macros.hpp>

// Replace the driver entry points and run the production request and poll path. The fake driver
// reproduces a presentation engine whose only time domain is stage-local (Mesa's Wayland WSI).
namespace
{
using ludus::foundation::uint32;
using ludus::foundation::uint64;
using ludus::foundation::usize;
using ludus::graphics::rhi::PresentationState;
namespace backend = ludus::graphics::rhi::backend;
namespace internal = ludus::graphics::rhi::internal;
namespace timing = ludus::foundation::time;

constexpr usize DOMAIN_CAPACITY = 2;
constexpr uint64 STAGE_DOMAIN_ID = 7;
constexpr uint64 MONOTONIC_DOMAIN_ID = 9;
constexpr uint64 REFRESH_NANOSECONDS = 16'664'486;
/// The fake display clock starts this far behind the monotonic clock.
constexpr uint64 STAGE_CLOCK_LAG = 5'000'000;
/// The image reached the display this long before the calibration reading.
constexpr uint64 DISPLAY_AGE = 30'000;
constexpr uint32 EXPECTED_CALIBRATION_ATTEMPTS = 3;

struct DriverFixture final
{
    ludus::foundation::StaticArray<VkTimeDomainKHR, DOMAIN_CAPACITY> Domains{};
    ludus::foundation::StaticArray<uint64, DOMAIN_CAPACITY> Identities{};
    uint32 DomainCount = 1;
    VkTimeDomainKHR ReportDomain = VK_TIME_DOMAIN_PRESENT_STAGE_LOCAL_EXT;
    uint64 ReportDomainId = STAGE_DOMAIN_ID;
    uint64 ReportTime = 0;
    VkResult CalibrationResult = VK_SUCCESS;
    uint64 Deviation = 0;
    bool HasStageClock = true;
    uint32 CalibrationCalls = 0;
    uint64 MonotonicReading = 0;
    uint64 StageReading = 0;
    VkSwapchainCalibratedTimestampInfoEXT CalibrationSource{};
};
DriverFixture gDriver;

VKAPI_ATTR VkResult VKAPI_CALL QueryCapabilities(VkPhysicalDevice,
                                                 const VkPhysicalDeviceSurfaceInfo2KHR*,
                                                 VkSurfaceCapabilities2KHR* outCapabilities) noexcept
{
    VkPresentTimingSurfaceCapabilitiesEXT* timingCapabilities =
        static_cast<VkPresentTimingSurfaceCapabilitiesEXT*>(outCapabilities->pNext);
    timingCapabilities->presentTimingSupported = VK_TRUE;
    timingCapabilities->presentStageQueries =
        VK_PRESENT_STAGE_QUEUE_OPERATIONS_END_BIT_EXT | VK_PRESENT_STAGE_IMAGE_FIRST_PIXEL_OUT_BIT_EXT;
    static_cast<VkSurfaceCapabilitiesPresentId2KHR*>(timingCapabilities->pNext)->presentId2Supported = VK_TRUE;
    return VK_SUCCESS;
}
VKAPI_ATTR VkResult VKAPI_CALL QueryDomains(VkDevice,
                                            VkSwapchainKHR,
                                            VkSwapchainTimeDomainPropertiesEXT* inoutProperties,
                                            uint64* outCounter) noexcept
{
    *outCounter = 1;
    inoutProperties->timeDomainCount = gDriver.DomainCount;
    for (uint32 index = 0; index < gDriver.DomainCount; ++index)
    {
        inoutProperties->pTimeDomains[index] = gDriver.Domains[index];
        inoutProperties->pTimeDomainIds[index] = gDriver.Identities[index];
    }
    return VK_SUCCESS;
}
VKAPI_ATTR VkResult VKAPI_CALL SetQueueSize(VkDevice, VkSwapchainKHR, uint32) noexcept
{
    return VK_SUCCESS;
}
VKAPI_ATTR VkResult VKAPI_CALL QueryRefresh(VkDevice,
                                            VkSwapchainKHR,
                                            VkSwapchainTimingPropertiesEXT* outProperties,
                                            uint64* outCounter) noexcept
{
    *outCounter = 1;
    outProperties->refreshDuration = REFRESH_NANOSECONDS;
    outProperties->refreshInterval = REFRESH_NANOSECONDS;
    return VK_SUCCESS;
}
VKAPI_ATTR VkResult VKAPI_CALL QueryReports(VkDevice,
                                            const VkPastPresentationTimingInfoEXT*,
                                            VkPastPresentationTimingPropertiesEXT* inoutResults) noexcept
{
    inoutResults->presentationTimingCount = 1;
    VkPastPresentationTimingEXT& report = inoutResults->pPresentationTimings[0];
    report.presentId = 1;
    report.presentStageCount = 1;
    report.pPresentStages[0] = { .stage = VK_PRESENT_STAGE_IMAGE_FIRST_PIXEL_OUT_BIT_EXT, .time = gDriver.ReportTime };
    report.timeDomain = gDriver.ReportDomain;
    report.timeDomainId = gDriver.ReportDomainId;
    report.reportComplete = VK_TRUE;
    return VK_SUCCESS;
}
VKAPI_ATTR VkResult VKAPI_CALL SampleClocks(VkDevice,
                                            uint32 count,
                                            const VkCalibratedTimestampInfoKHR* domains,
                                            // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): Vulkan signature
                                            uint64* outTimestamps,
                                            uint64* outDeviation) noexcept
{
    ++gDriver.CalibrationCalls;
    gDriver.MonotonicReading = timing::NowTicks();
    gDriver.StageReading = gDriver.HasStageClock == true ? gDriver.MonotonicReading - STAGE_CLOCK_LAG : 0;
    for (uint32 index = 0; index < count; ++index)
    {
        const bool isStage = domains[index].timeDomain == VK_TIME_DOMAIN_PRESENT_STAGE_LOCAL_EXT;
        outTimestamps[index] = isStage == true ? gDriver.StageReading : gDriver.MonotonicReading;
        if (isStage == true && domains[index].pNext != nullptr)
        {
            gDriver.CalibrationSource =
                *static_cast<const VkSwapchainCalibratedTimestampInfoEXT*>(domains[index].pNext);
        }
    }
    *outDeviation = gDriver.Deviation;
    return gDriver.CalibrationResult;
}

/// Installs the fake driver and restores the previous entry points for later cases.
class DriverScope final
{
public:
    DriverScope() noexcept
    {
        gDriver = {};
        gDriver.Domains[0] = VK_TIME_DOMAIN_PRESENT_STAGE_LOCAL_EXT;
        gDriver.Identities[0] = STAGE_DOMAIN_ID;
        gDriver.ReportTime = timing::NowTicks() - STAGE_CLOCK_LAG - DISPLAY_AGE;
        vkGetPhysicalDeviceSurfaceCapabilities2KHR = QueryCapabilities;
        vkGetSwapchainTimeDomainPropertiesEXT = QueryDomains;
        vkSetSwapchainPresentTimingQueueSizeEXT = SetQueueSize;
        vkGetSwapchainTimingPropertiesEXT = QueryRefresh;
        vkGetPastPresentationTimingEXT = QueryReports;
        vkGetCalibratedTimestampsKHR = SampleClocks;
        internal::GetPresentationHistory(0).Reset();
    }
    ~DriverScope()
    {
        vkGetPhysicalDeviceSurfaceCapabilities2KHR = mCapabilities;
        vkGetSwapchainTimeDomainPropertiesEXT = mDomains;
        vkSetSwapchainPresentTimingQueueSizeEXT = mQueueSize;
        vkGetSwapchainTimingPropertiesEXT = mRefresh;
        vkGetPastPresentationTimingEXT = mReports;
        vkGetCalibratedTimestampsKHR = mCalibration;
        internal::GetPresentationHistory(0).Reset();
    }
    DriverScope(const DriverScope&) = delete;
    DriverScope& operator=(const DriverScope&) = delete;

private:
    PFN_vkGetPhysicalDeviceSurfaceCapabilities2KHR mCapabilities = vkGetPhysicalDeviceSurfaceCapabilities2KHR;
    PFN_vkGetSwapchainTimeDomainPropertiesEXT mDomains = vkGetSwapchainTimeDomainPropertiesEXT;
    PFN_vkSetSwapchainPresentTimingQueueSizeEXT mQueueSize = vkSetSwapchainPresentTimingQueueSizeEXT;
    PFN_vkGetSwapchainTimingPropertiesEXT mRefresh = vkGetSwapchainTimingPropertiesEXT;
    PFN_vkGetPastPresentationTimingEXT mReports = vkGetPastPresentationTimingEXT;
    PFN_vkGetCalibratedTimestampsKHR mCalibration = vkGetCalibratedTimestampsKHR;
};

/// The production swapchain setup, one present request and one poll.
struct PresentedFrame final
{
    VkSwapchainCreateInfoKHR Swapchain
    {
        .sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR,
        .pNext = nullptr,
        .flags = 0,
        .surface = VK_NULL_HANDLE,
        .minImageCount = 2,
        .imageFormat = VK_FORMAT_R8G8B8A8_SRGB,
        .imageColorSpace = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR,
        .imageExtent = { .width = 1, .height = 1 },
        .imageArrayLayers = 1,
        .imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT,
        .imageSharingMode = VK_SHARING_MODE_EXCLUSIVE,
        .queueFamilyIndexCount = 0,
        .pQueueFamilyIndices = nullptr,
        .preTransform = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR,
        .compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR,
        .presentMode = VK_PRESENT_MODE_FIFO_KHR,
        .clipped = VK_TRUE,
        .oldSwapchain = VK_NULL_HANDLE,
    };
    VkPresentInfoKHR Present{};
    backend::PresentationRequest Request{};
    ludus::graphics::rhi::PresentationFeedback Feedback{};
};
void PresentOneFrame(PresentedFrame& outFrame) noexcept
{
    // The fake driver never dereferences the handle. It only has to differ from null.
    static uint64 storage = 0;
    const VkSwapchainKHR swapchain = reinterpret_cast<VkSwapchainKHR>(&storage);
    backend::VulkanPresentation presentation;
    presentation.Configure(VK_NULL_HANDLE, { .HasTiming = true }, outFrame.Swapchain);
    presentation.Connect(VK_NULL_HANDLE, swapchain);
    presentation.Prepare(VK_NULL_HANDLE, swapchain, 0, outFrame.Present, outFrame.Request);
    presentation.Poll(VK_NULL_HANDLE, swapchain, internal::GetPresentationHistory(0));
    outFrame.Feedback = internal::GetPresentationHistory(0).Read(1);
}
} // namespace

TEST_CASE("Stage-local presentation times convert to the monotonic clock", "[rhi][presentation][vulkan]")
{
    const DriverScope driver;
    PresentedFrame frame;
    PresentOneFrame(frame);
    CHECK((frame.Swapchain.flags & VK_SWAPCHAIN_CREATE_PRESENT_TIMING_BIT_EXT) != 0);
    CHECK((frame.Swapchain.flags & VK_SWAPCHAIN_CREATE_PRESENT_ID_2_BIT_KHR) != 0);
    REQUIRE(frame.Present.pNext == &frame.Request.Timings);
    CHECK(frame.Request.Timing.timeDomainId == STAGE_DOMAIN_ID);
    CHECK(frame.Request.Timing.targetTime == 0);
    CHECK(gDriver.CalibrationCalls == 1);
    CHECK(gDriver.CalibrationSource.sType == VK_STRUCTURE_TYPE_SWAPCHAIN_CALIBRATED_TIMESTAMP_INFO_EXT);
    CHECK(gDriver.CalibrationSource.presentStage == VK_PRESENT_STAGE_IMAGE_FIRST_PIXEL_OUT_BIT_EXT);
    CHECK(gDriver.CalibrationSource.timeDomainId == STAGE_DOMAIN_ID);
    CHECK(frame.Feedback.State == PresentationState::Available);
    CHECK(frame.Feedback.PresentedTime.Nanoseconds == gDriver.ReportTime + STAGE_CLOCK_LAG);
    CHECK(frame.Feedback.RefreshInterval.Nanoseconds == REFRESH_NANOSECONDS);
    CHECK(frame.Feedback.IsVariableRefresh == false);
}

TEST_CASE("A monotonic presentation domain is preferred and needs no calibration", "[rhi][presentation][vulkan]")
{
    const DriverScope driver;
    gDriver.DomainCount = DOMAIN_CAPACITY;
    gDriver.Domains[1] = VK_TIME_DOMAIN_CLOCK_MONOTONIC_KHR;
    gDriver.Identities[1] = MONOTONIC_DOMAIN_ID;
    gDriver.ReportDomain = VK_TIME_DOMAIN_CLOCK_MONOTONIC_KHR;
    gDriver.ReportDomainId = MONOTONIC_DOMAIN_ID;
    PresentedFrame frame;
    PresentOneFrame(frame);
    CHECK(frame.Request.Timing.timeDomainId == MONOTONIC_DOMAIN_ID);
    CHECK(gDriver.CalibrationCalls == 0);
    CHECK(frame.Feedback.State == PresentationState::Available);
    CHECK(frame.Feedback.PresentedTime.Nanoseconds == gDriver.ReportTime);
}

TEST_CASE("Unusable presentation clocks report no display time", "[rhi][presentation][vulkan]")
{
    const DriverScope driver;
    PresentedFrame frame;
    SECTION("The uncertainty stays above the limit")
    {
        gDriver.Deviation = internal::MAX_CLOCK_UNCERTAINTY_NANOSECONDS + 1;
        PresentOneFrame(frame);
        CHECK(gDriver.CalibrationCalls == EXPECTED_CALIBRATION_ATTEMPTS);
    }
    SECTION("The driver rejects the calibration")
    {
        gDriver.CalibrationResult = VK_ERROR_OUT_OF_HOST_MEMORY;
        PresentOneFrame(frame);
        CHECK(gDriver.CalibrationCalls == 1);
    }
    SECTION("The stage clock is no longer supported")
    {
        gDriver.HasStageClock = false;
        PresentOneFrame(frame);
    }
    SECTION("The image never reached the display stage")
    {
        gDriver.ReportTime = 0;
        PresentOneFrame(frame);
        CHECK(gDriver.CalibrationCalls == 0);
    }
    SECTION("The report arrives in a clock that cannot be converted")
    {
        gDriver.ReportDomain = VK_TIME_DOMAIN_CLOCK_MONOTONIC_RAW_KHR;
        PresentOneFrame(frame);
        CHECK(gDriver.CalibrationCalls == 0);
    }
    CHECK(frame.Feedback.State == PresentationState::Unavailable);
    CHECK(frame.Feedback.PresentedTime.Nanoseconds == 0);
    // The refresh interval is known independently of the display time.
    CHECK(frame.Feedback.RefreshInterval.Nanoseconds == REFRESH_NANOSECONDS);
}

TEST_CASE("A swapchain without a usable time domain presents without a timing request", "[rhi][presentation][vulkan]")
{
    const DriverScope driver;
    PresentedFrame frame;
    SECTION("Only a raw monotonic domain is offered")
    {
        gDriver.Domains[0] = VK_TIME_DOMAIN_CLOCK_MONOTONIC_RAW_KHR;
        PresentOneFrame(frame);
    }
    SECTION("The stage-local domain cannot be calibrated")
    {
        vkGetCalibratedTimestampsKHR = nullptr;
        PresentOneFrame(frame);
    }
    CHECK(frame.Present.pNext == nullptr);
    CHECK(frame.Feedback.State == PresentationState::Unavailable);
    CHECK(frame.Feedback.PresentedTime.Nanoseconds == 0);
}

TEST_CASE("Calibrated display times keep their distance from the clock reading", "[rhi][presentation][vulkan]")
{
    constexpr uint64 HOST = 1'000;
    constexpr uint64 DISPLAY = 50;
    constexpr uint64 MAXIMUM = ~uint64{0};
    constexpr uint64 LIMIT = internal::MAX_CLOCK_UNCERTAINTY_NANOSECONDS;
    CHECK(internal::MapCalibratedTime(HOST, DISPLAY, 0, DISPLAY) == HOST);
    CHECK(internal::MapCalibratedTime(HOST, DISPLAY, LIMIT, DISPLAY - 20) == HOST - 20);
    CHECK(internal::MapCalibratedTime(HOST, DISPLAY, LIMIT, DISPLAY + 20) == HOST + 20);
    CHECK(internal::MapCalibratedTime(HOST, DISPLAY, LIMIT + 1, DISPLAY) == 0);
    CHECK(internal::MapCalibratedTime(0, DISPLAY, 0, DISPLAY) == 0);
    CHECK(internal::MapCalibratedTime(HOST, 0, 0, DISPLAY) == 0);
    CHECK(internal::MapCalibratedTime(HOST, DISPLAY, 0, 0) == 0);
    CHECK(internal::MapCalibratedTime(DISPLAY, HOST, 0, 1) == 0);
    CHECK(internal::MapCalibratedTime(MAXIMUM, 1, 0, 2) == 0);
}
