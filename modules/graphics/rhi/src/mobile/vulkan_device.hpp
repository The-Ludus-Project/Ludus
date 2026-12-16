#pragma once

#include "fixture.hpp"

#include <vulkan/vulkan.h>

namespace ludus::graphics::rhi::mobile
{
struct VulkanDevice
{
    VkInstance Instance = VK_NULL_HANDLE;
    VkPhysicalDevice Physical = VK_NULL_HANDLE;
    VkDevice Device = VK_NULL_HANDLE;
    VkQueue Queue = VK_NULL_HANDLE;
    uint32 QueueFamily = 0;
    uint32 TimestampBits = 0;
    foundation::float32 TimestampPeriod = 0;
};

[[nodiscard]] bool CreateAndroidInstance(ReportGraphics report, VulkanDevice& inoutContext) noexcept;
[[nodiscard]] bool
CreateAndroidDevice(ReportGraphics report, VkSurfaceKHR surface, VulkanDevice& inoutContext) noexcept;
} // namespace ludus::graphics::rhi::mobile
