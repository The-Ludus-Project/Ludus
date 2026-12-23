#include "internal/presentation_vulkan.h"
#include "internal/measurement.h"
#include "internal/surface.h"
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/time/time.hpp>

// Thanks to the Khronos Vulkan Working Group, Vulkan Specification, WSI,
// VK_EXT_present_timing and VK_GOOGLE_display_timing. Query only display stages
// and publish only CLOCK_MONOTONIC nanoseconds, the Linux/Android NowTicks domain.
// The stage-local clock is the only domain the extension requires. Sample it with the
// monotonic clock through VkSwapchainCalibratedTimestampInfoEXT and convert each report.
// https://github.com/KhronosGroup/Vulkan-Docs/blob/main/proposals/VK_EXT_present_timing.adoc
// https://docs.vulkan.org/refpages/latest/refpages/source/VkSwapchainCalibratedTimestampInfoEXT.html
// https://docs.vulkan.org/refpages/latest/refpages/source/VK_EXT_present_timing.html
// https://docs.vulkan.org/refpages/latest/refpages/source/VK_GOOGLE_display_timing.html
namespace ludus::graphics::rhi::backend
{
using namespace foundation;
namespace
{
constexpr uint32 QUEUE_SIZE = PRESENTATION_HISTORY_SIZE;
constexpr uint32 DOMAIN_CAPACITY = 16;
constexpr VkTimeDomainKHR MONOTONIC = VK_TIME_DOMAIN_CLOCK_MONOTONIC_KHR;
constexpr VkTimeDomainKHR STAGE_LOCAL = VK_TIME_DOMAIN_PRESENT_STAGE_LOCAL_EXT;
constexpr uint32 CALIBRATED_CLOCK_COUNT = 2;
constexpr usize MONOTONIC_CLOCK_INDEX = 0;
constexpr usize STAGE_CLOCK_INDEX = 1;
/// Preemption between the two clock reads can exceed the uncertainty limit. Retry without waiting.
constexpr uint32 MAX_CALIBRATION_ATTEMPTS = 3;
/// One simultaneous reading of a stage-local display clock and NowTicks. Zero clocks mean no usable reading.
struct StageClock final
{
    uint64 DomainId = 0;
    uint64 Monotonic = 0;
    uint64 Stage = 0;
    uint64 Uncertainty = 0;
    bool IsSampled = false;
};
StageClock SampleStageClock(VkDevice device, const VkSwapchainCalibratedTimestampInfoEXT& source) noexcept
{
    StageClock clock{ .DomainId = source.timeDomainId, .IsSampled = true };
    StaticArray<VkCalibratedTimestampInfoKHR, CALIBRATED_CLOCK_COUNT> domains{};
    domains[MONOTONIC_CLOCK_INDEX].sType = VK_STRUCTURE_TYPE_CALIBRATED_TIMESTAMP_INFO_KHR;
    domains[MONOTONIC_CLOCK_INDEX].timeDomain = MONOTONIC;
    domains[STAGE_CLOCK_INDEX].sType = VK_STRUCTURE_TYPE_CALIBRATED_TIMESTAMP_INFO_KHR;
    domains[STAGE_CLOCK_INDEX].pNext = &source;
    domains[STAGE_CLOCK_INDEX].timeDomain = STAGE_LOCAL;
    for (uint32 attempt = 0; attempt < MAX_CALIBRATION_ATTEMPTS; ++attempt)
    {
        StaticArray<uint64, CALIBRATED_CLOCK_COUNT> timestamps{};
        uint64 deviation = 0;
        const uint64 before = time::NowTicks();
        const VkResult status = vkGetCalibratedTimestampsKHR(device,
                                                             CALIBRATED_CLOCK_COUNT,
                                                             domains.GetData(),
                                                             timestamps.GetData(),
                                                             &deviation);
        const uint64 after = time::NowTicks();
        const uint64 monotonic = timestamps[MONOTONIC_CLOCK_INDEX];
        // Bracketing proves that the monotonic domain is the NowTicks clock.
        if (status != VK_SUCCESS || monotonic < before || monotonic > after)
        {
            return clock;
        }
        if (deviation <= internal::MAX_CLOCK_UNCERTAINTY_NANOSECONDS)
        {
            clock.Monotonic = monotonic;
            clock.Stage = timestamps[STAGE_CLOCK_INDEX];
            clock.Uncertainty = deviation;
            return clock;
        }
    }
    return clock;
}
} // namespace
void VulkanPresentation::Configure(VkPhysicalDevice physical,
                                   PresentationExtensions extensions,
                                   VkSwapchainCreateInfoKHR& inoutInfo) noexcept
{
    *this = {};
    mHasGoogle = extensions.HasGoogle && vkGetPastPresentationTimingGOOGLE != nullptr &&
                 vkGetRefreshCycleDurationGOOGLE != nullptr;
    if (extensions.HasTiming == false || vkGetPhysicalDeviceSurfaceCapabilities2KHR == nullptr ||
        vkGetSwapchainTimeDomainPropertiesEXT == nullptr || vkSetSwapchainPresentTimingQueueSizeEXT == nullptr ||
        vkGetPastPresentationTimingEXT == nullptr || vkGetSwapchainTimingPropertiesEXT == nullptr)
    {
        return;
    }
    VkSurfaceCapabilitiesPresentId2KHR identity{};
    identity.sType = VK_STRUCTURE_TYPE_SURFACE_CAPABILITIES_PRESENT_ID_2_KHR;
    VkPresentTimingSurfaceCapabilitiesEXT timing{};
    timing.sType = VK_STRUCTURE_TYPE_PRESENT_TIMING_SURFACE_CAPABILITIES_EXT;
    timing.pNext = &identity;
    VkSurfaceCapabilities2KHR capabilities
    {
        .sType = VK_STRUCTURE_TYPE_SURFACE_CAPABILITIES_2_KHR,
        .pNext = &timing,
        .surfaceCapabilities = { .currentTransform = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR },
    };
    VkPhysicalDeviceSurfaceInfo2KHR surface{};
    surface.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SURFACE_INFO_2_KHR;
    surface.surface = inoutInfo.surface;
    if (vkGetPhysicalDeviceSurfaceCapabilities2KHR(physical, &surface, &capabilities) != VK_SUCCESS ||
        identity.presentId2Supported != VK_TRUE || timing.presentTimingSupported != VK_TRUE)
    {
        return;
    }
    mStage = timing.presentStageQueries & VK_PRESENT_STAGE_IMAGE_FIRST_PIXEL_VISIBLE_BIT_EXT;
    if (mStage == 0)
    {
        mStage = timing.presentStageQueries & VK_PRESENT_STAGE_IMAGE_FIRST_PIXEL_OUT_BIT_EXT;
    }
    if (mStage != 0)
    {
        inoutInfo.flags |= VK_SWAPCHAIN_CREATE_PRESENT_ID_2_BIT_KHR | VK_SWAPCHAIN_CREATE_PRESENT_TIMING_BIT_EXT;
    }
}
void VulkanPresentation::Connect(VkDevice device, VkSwapchainKHR swapchain) noexcept
{
    if (mStage == 0)
    {
        return;
    }
    StaticArray<VkTimeDomainKHR, DOMAIN_CAPACITY> domains{};
    StaticArray<uint64, DOMAIN_CAPACITY> identities{};
    VkSwapchainTimeDomainPropertiesEXT properties{};
    properties.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_TIME_DOMAIN_PROPERTIES_EXT;
    properties.timeDomainCount = DOMAIN_CAPACITY;
    properties.pTimeDomains = domains.GetData();
    properties.pTimeDomainIds = identities.GetData();
    uint64 counter = 0;
    if (vkGetSwapchainTimeDomainPropertiesEXT(device, swapchain, &properties, &counter) != VK_SUCCESS)
    {
        return;
    }
    // A monotonic domain needs no conversion. Otherwise calibrate the stage-local one.
    bool hasDomain = false;
    for (uint32 index = 0; index < properties.timeDomainCount; ++index)
    {
        const bool isMonotonic = domains[index] == MONOTONIC;
        if (isMonotonic == true ||
            (hasDomain == false && domains[index] == STAGE_LOCAL && vkGetCalibratedTimestampsKHR != nullptr))
        {
            mDomain = identities[index];
            hasDomain = true;
        }
        if (isMonotonic == true)
        {
            break;
        }
    }
    mHasTiming =
        hasDomain == true && vkSetSwapchainPresentTimingQueueSizeEXT(device, swapchain, QUEUE_SIZE) == VK_SUCCESS;
}
void VulkanPresentation::Poll(VkDevice device,
                              VkSwapchainKHR swapchain,
                              internal::PresentationHistory& inoutHistory) noexcept
{
    if (swapchain == VK_NULL_HANDLE)
    {
        return;
    }
    if (mHasTiming == true)
    {
        if (mOutstanding == 0)
        {
            return;
        }
        StaticArray<VkPastPresentationTimingEXT, QUEUE_SIZE> reports{};
        StaticArray<VkPresentStageTimeEXT, QUEUE_SIZE> stages{};
        for (uint32 index = 0; index < QUEUE_SIZE; ++index)
        {
            reports[index].sType = VK_STRUCTURE_TYPE_PAST_PRESENTATION_TIMING_EXT;
            reports[index].presentStageCount = 1;
            reports[index].pPresentStages = &stages[index];
        }
        VkPastPresentationTimingInfoEXT query{};
        query.sType = VK_STRUCTURE_TYPE_PAST_PRESENTATION_TIMING_INFO_EXT;
        query.swapchain = swapchain;
        VkPastPresentationTimingPropertiesEXT results{};
        results.sType = VK_STRUCTURE_TYPE_PAST_PRESENTATION_TIMING_PROPERTIES_EXT;
        results.presentationTimingCount = QUEUE_SIZE;
        results.pPresentationTimings = reports.GetData();
        const VkResult status = vkGetPastPresentationTimingEXT(device, &query, &results);
        if (status != VK_SUCCESS && status != VK_INCOMPLETE)
        {
            inoutHistory.FinishPending(PresentationState::Failed);
            mHasTiming = false;
            return;
        }
        // Calibrate after the driver returns results, so the reading is close to the converted times.
        StageClock clock;
        for (uint32 index = 0; index < results.presentationTimingCount; ++index)
        {
            const VkPastPresentationTimingEXT& report = reports[index];
            if (report.reportComplete == VK_TRUE)
            {
                if (mOutstanding != 0)
                {
                    --mOutstanding;
                }
                uint64 displayed =
                    report.presentStageCount == 1 && stages[index].stage == mStage ? stages[index].time : 0;
                // The driver may report in another domain than the one requested.
                if (displayed != 0 && report.timeDomain == STAGE_LOCAL && vkGetCalibratedTimestampsKHR != nullptr)
                {
                    if (clock.IsSampled == false || clock.DomainId != report.timeDomainId)
                    {
                        const VkSwapchainCalibratedTimestampInfoEXT source
                        {
                            .sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CALIBRATED_TIMESTAMP_INFO_EXT,
                            .swapchain = swapchain,
                            .presentStage = mStage,
                            .timeDomainId = report.timeDomainId,
                        };
                        clock = SampleStageClock(device, source);
                    }
                    displayed = internal::MapCalibratedTime(clock.Monotonic, clock.Stage, clock.Uncertainty, displayed);
                }
                else if (report.timeDomain != MONOTONIC)
                {
                    displayed = 0;
                }
                inoutHistory.Resolve(report.presentId, {displayed}, PresentationState::Unavailable);
            }
        }
    }
    else if (mHasGoogle == true)
    {
        StaticArray<VkPastPresentationTimingGOOGLE, QUEUE_SIZE> reports{};
        uint32 count = QUEUE_SIZE;
        const VkResult status = vkGetPastPresentationTimingGOOGLE(device, swapchain, &count, reports.GetData());
        if (status != VK_SUCCESS && status != VK_INCOMPLETE)
        {
            inoutHistory.FinishPending(PresentationState::Failed);
            return;
        }
        for (uint32 index = 0; index < count; ++index)
        {
            inoutHistory.Resolve(reports[index].presentID,
                                 {reports[index].actualPresentTime},
                                 PresentationState::Unavailable);
        }
    }
}
void VulkanPresentation::Prepare(VkDevice device,
                                 VkSwapchainKHR swapchain,
                                 usize slot,
                                 VkPresentInfoKHR& inoutPresent,
                                 PresentationRequest& outRequest) noexcept
{
    internal::PresentationHistory& history = internal::GetPresentationHistory(slot);
    Poll(device, swapchain, history);
    outRequest.Submission = internal::GetSurfaceSubmittedFrames(slot) + 1;
    if (mHasTiming == true)
    {
        if (mOutstanding >= QUEUE_SIZE)
        {
            return;
        }
        PresentationFeedback& record = history.Begin(outRequest.Submission);
        VkSwapchainTimingPropertiesEXT properties{};
        properties.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_TIMING_PROPERTIES_EXT;
        uint64 counter = 0;
        if (vkGetSwapchainTimingPropertiesEXT(device, swapchain, &properties, &counter) == VK_SUCCESS)
        {
            record.RefreshInterval.Nanoseconds = properties.refreshDuration;
            record.IsVariableRefresh = properties.refreshInterval == ~uint64{0};
        }
        outRequest.Identity.sType = VK_STRUCTURE_TYPE_PRESENT_ID_2_KHR;
        outRequest.Identity.pNext = inoutPresent.pNext;
        outRequest.Identity.swapchainCount = 1;
        outRequest.Identity.pPresentIds = &outRequest.Submission;
        outRequest.Timing.sType = VK_STRUCTURE_TYPE_PRESENT_TIMING_INFO_EXT;
        outRequest.Timing.timeDomainId = mDomain;
        outRequest.Timing.presentStageQueries = mStage;
        outRequest.Timings.sType = VK_STRUCTURE_TYPE_PRESENT_TIMINGS_INFO_EXT;
        outRequest.Timings.pNext = &outRequest.Identity;
        outRequest.Timings.swapchainCount = 1;
        outRequest.Timings.pTimingInfos = &outRequest.Timing;
        inoutPresent.pNext = &outRequest.Timings;
        ++mOutstanding;
    }
    else if (mHasGoogle == true && outRequest.Submission <= ~uint32{0})
    {
        PresentationFeedback& record = history.Begin(outRequest.Submission);
        VkRefreshCycleDurationGOOGLE refresh{};
        if (vkGetRefreshCycleDurationGOOGLE(device, swapchain, &refresh) == VK_SUCCESS)
        {
            record.RefreshInterval.Nanoseconds = refresh.refreshDuration;
        }
        outRequest.GoogleTime.presentID = static_cast<uint32>(outRequest.Submission);
        outRequest.GoogleTimes.sType = VK_STRUCTURE_TYPE_PRESENT_TIMES_INFO_GOOGLE;
        outRequest.GoogleTimes.pNext = inoutPresent.pNext;
        outRequest.GoogleTimes.swapchainCount = 1;
        outRequest.GoogleTimes.pTimes = &outRequest.GoogleTime;
        inoutPresent.pNext = &outRequest.GoogleTimes;
    }
}
} // namespace ludus::graphics::rhi::backend
