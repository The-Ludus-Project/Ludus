#include "internal/presentation_vulkan.h"
#include "internal/surface.h"
#include <ludus/foundation/containers/static_array.hpp>

// Thanks to the Khronos Vulkan Working Group, Vulkan Specification, WSI,
// VK_EXT_present_timing and VK_GOOGLE_display_timing. Query only display stages
// and accept only CLOCK_MONOTONIC nanoseconds, the Linux/Android NowTicks domain.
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
    for (uint32 index = 0; index < properties.timeDomainCount; ++index)
    {
        if (domains[index] == MONOTONIC)
        {
            mDomain = identities[index];
            mHasTiming = vkSetSwapchainPresentTimingQueueSizeEXT(device, swapchain, QUEUE_SIZE) == VK_SUCCESS;
            return;
        }
    }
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
        for (uint32 index = 0; index < results.presentationTimingCount; ++index)
        {
            const VkPastPresentationTimingEXT& report = reports[index];
            if (report.reportComplete == VK_TRUE)
            {
                if (mOutstanding != 0)
                {
                    --mOutstanding;
                }
                const bool hasTime =
                    report.timeDomain == MONOTONIC && report.presentStageCount == 1 && stages[index].stage == mStage;
                inoutHistory.Resolve(report.presentId,
                                     {hasTime == true ? stages[index].time : 0},
                                     PresentationState::Unavailable);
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
