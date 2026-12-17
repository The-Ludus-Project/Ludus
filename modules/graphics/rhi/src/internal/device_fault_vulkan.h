#pragma once

#include <ludus/foundation/base/config.h>

#if defined(LUDUS_RHI_DEVICE_FAULT_DIAGNOSTICS) && (defined(LUDUS_BUILD_DEBUG) || defined(LUDUS_BUILD_DEVELOPMENT))

#    include <ludus/foundation/base/types.h>
#    include <ludus/foundation/containers/static_array.hpp>
#    include <ludus/graphics/rhi/gpu_scope.h>

#    include <volk.h>

namespace ludus::graphics::rhi::backend
{
inline constexpr foundation::uint32 MAX_VULKAN_FAULT_LABEL_RUNS = 64;

struct VulkanPassLabelRun final
{
    GpuDebugName Label;
    foundation::uint32 LastPass = 0;
};

struct VulkanPassMarker final
{
    VkBuffer Buffer = VK_NULL_HANDLE;
    VkDeviceMemory Memory = VK_NULL_HANDLE;
    volatile foundation::uint32* MappedOrNull = nullptr;
    foundation::StaticArray<VulkanPassLabelRun, MAX_VULKAN_FAULT_LABEL_RUNS> Runs{};
    foundation::uint32 RunCount = 0;
    foundation::uint32 Count = 0;
    foundation::uint64 Submission = 0;
    bool HasTruncated = false;
};

[[nodiscard]] VkResult
CreateVulkanPassMarker(VkPhysicalDevice physical, VkDevice device, VulkanPassMarker& outMarker) noexcept;
void ReleaseVulkanPassMarker(VkDevice device, VulkanPassMarker& inoutMarker) noexcept;
/// Only after the frame's fence has completed, before recording a new command buffer.
void ResetVulkanPassMarker(VulkanPassMarker& inoutMarker) noexcept;
void WriteVulkanPassMarker(VkCommandBuffer command,
                           const GpuScopeDescription* scopeOrNull,
                           VulkanPassMarker& inoutMarker) noexcept;
/// Only after a native VK_ERROR_DEVICE_LOST. A zero or out-of-range word has no evidence.
[[nodiscard]] foundation::uint32 ReadVulkanPassMarker(const VulkanPassMarker& marker, GpuDebugName& outLabel) noexcept;

[[nodiscard]] bool SupportsVulkanDeviceFault(VkPhysicalDevice physical) noexcept;
void LogVulkanDeviceFault(VkDevice device, PFN_vkGetDeviceFaultInfoEXT getFaultInfo) noexcept;
} // namespace ludus::graphics::rhi::backend

#endif
