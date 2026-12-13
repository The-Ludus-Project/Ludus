#pragma once
#include "presentation.h"
#include <volk.h>

namespace ludus::graphics::rhi::backend
{
struct PresentationExtensions final
{
    bool HasTiming = false;
    bool HasGoogle = false;
};
/// Pointers in the present chain borrow this object until vkQueuePresentKHR returns.
struct PresentationRequest final
{
    foundation::uint64 Submission = 0;
    VkPresentId2KHR Identity{};
    VkPresentTimingInfoEXT Timing{};
    VkPresentTimingsInfoEXT Timings{};
    VkPresentTimeGOOGLE GoogleTime{};
    VkPresentTimesInfoGOOGLE GoogleTimes{};
};
/// One swapchain's optional display queue. Never wait for a slot or request a target time.
class VulkanPresentation final
{
public:
    void Configure(VkPhysicalDevice physical,
                   PresentationExtensions extensions,
                   VkSwapchainCreateInfoKHR& inoutInfo) noexcept;
    void Connect(VkDevice device, VkSwapchainKHR swapchain) noexcept;
    void Poll(VkDevice device, VkSwapchainKHR swapchain, internal::PresentationHistory& inoutHistory) noexcept;
    void Prepare(VkDevice device,
                 VkSwapchainKHR swapchain,
                 foundation::usize slot,
                 VkPresentInfoKHR& inoutPresent,
                 PresentationRequest& outRequest) noexcept;

private:
    bool mHasTiming = false;
    bool mHasGoogle = false;
    foundation::uint64 mDomain = 0;
    foundation::uint32 mOutstanding = 0;
    VkPresentStageFlagsEXT mStage = 0;
};
} // namespace ludus::graphics::rhi::backend
