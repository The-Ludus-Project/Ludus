#include "internal/device_fault_vulkan.h"

#if defined(LUDUS_RHI_DEVICE_FAULT_DIAGNOSTICS) && (defined(LUDUS_BUILD_DEBUG) || defined(LUDUS_BUILD_DEVELOPMENT))

#    include <ludus/foundation/logging/log_format.hpp>

#    include <string_view>

namespace ludus::graphics::rhi::backend
{
namespace
{
using namespace foundation;
constexpr logging::LogCategory LOG_RHI{"RHI"};
constexpr uint32 MAX_FAULT_ADDRESS_RECORDS = 16;
constexpr uint32 MAX_FAULT_VENDOR_RECORDS = 16;
constexpr VkMemoryPropertyFlags MARKER_MEMORY_FLAGS =
    VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;

template <usize Capacity>
std::string_view ReadFaultDescription(const char (&description)[Capacity]) noexcept
{
    usize length = 0;
    while (length < Capacity && description[length] != '\0')
    {
        ++length;
    }
    return {description, length};
}

VkResult AllocateMarkerMemory(VkPhysicalDevice physical, VkDevice device, VulkanPassMarker& inoutMarker) noexcept
{
    VkMemoryRequirements requirements{};
    vkGetBufferMemoryRequirements(device, inoutMarker.Buffer, &requirements);
    VkPhysicalDeviceMemoryProperties properties{};
    vkGetPhysicalDeviceMemoryProperties(physical, &properties);
    for (uint32 index = 0; index < properties.memoryTypeCount; ++index)
    {
        if ((requirements.memoryTypeBits & (1U << index)) == 0 ||
            (properties.memoryTypes[index].propertyFlags & MARKER_MEMORY_FLAGS) != MARKER_MEMORY_FLAGS)
        {
            continue;
        }
        const VkMemoryAllocateInfo description
        {
            .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
            .allocationSize = requirements.size,
            .memoryTypeIndex = index,
        };
        return vkAllocateMemory(device, &description, nullptr, &inoutMarker.Memory);
    }
    return VK_ERROR_FEATURE_NOT_PRESENT;
}
} // namespace

VkResult CreateVulkanPassMarker(VkPhysicalDevice physical, VkDevice device, VulkanPassMarker& outMarker) noexcept
{
    VulkanPassMarker marker;
    const VkBufferCreateInfo description
    {
        .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
        .size = sizeof(uint32),
        .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT,
        .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
    };
    VkResult result = vkCreateBuffer(device, &description, nullptr, &marker.Buffer);
    if (result == VK_SUCCESS)
    {
        result = AllocateMarkerMemory(physical, device, marker);
    }
    if (result == VK_SUCCESS)
    {
        result = vkBindBufferMemory(device, marker.Buffer, marker.Memory, 0);
    }
    if (result == VK_SUCCESS)
    {
        void* mappedOrNull = nullptr;
        result = vkMapMemory(device, marker.Memory, 0, sizeof(uint32), 0, &mappedOrNull);
        if (result == VK_SUCCESS)
        {
            marker.MappedOrNull = static_cast<uint32*>(mappedOrNull);
            outMarker = marker;
            return VK_SUCCESS;
        }
    }
    ReleaseVulkanPassMarker(device, marker);
    return result;
}

void ReleaseVulkanPassMarker(VkDevice device, VulkanPassMarker& inoutMarker) noexcept
{
    if (inoutMarker.MappedOrNull != nullptr)
    {
        vkUnmapMemory(device, inoutMarker.Memory);
    }
    vkDestroyBuffer(device, inoutMarker.Buffer, nullptr);
    vkFreeMemory(device, inoutMarker.Memory, nullptr);
    inoutMarker = {};
}

void ResetVulkanPassMarker(VulkanPassMarker& inoutMarker) noexcept
{
    if (inoutMarker.MappedOrNull != nullptr)
    {
        *inoutMarker.MappedOrNull = 0;
    }
    inoutMarker.RunCount = 0;
    inoutMarker.Count = 0;
    inoutMarker.Submission = 0;
    inoutMarker.HasTruncated = false;
}

void WriteVulkanPassMarker(VkCommandBuffer command,
                           const GpuScopeDescription* scopeOrNull,
                           VulkanPassMarker& inoutMarker) noexcept
{
    if (inoutMarker.MappedOrNull == nullptr || inoutMarker.HasTruncated == true)
    {
        return;
    }
    // The Light Transformer encoder dispatches many consecutive passes under one label.
    // Share only the label storage. Each transfer still identifies its physical pass.
    const GpuDebugName label{ .Text = scopeOrNull == nullptr ? GpuDebugName{}.Text : scopeOrNull->Name };
    const bool shouldStartRun =
        inoutMarker.RunCount == 0 || inoutMarker.Runs[inoutMarker.RunCount - 1].Label.Text != label.Text;
    if (inoutMarker.Count == UINT32_MAX ||
        (shouldStartRun == true && inoutMarker.RunCount == MAX_VULKAN_FAULT_LABEL_RUNS))
    {
        inoutMarker.HasTruncated = true;
        return;
    }
    if (shouldStartRun == true)
    {
        inoutMarker.Runs[inoutMarker.RunCount].Label = label;
        ++inoutMarker.RunCount;
    }
    ++inoutMarker.Count;
    inoutMarker.Runs[inoutMarker.RunCount - 1].LastPass = inoutMarker.Count;

    // Thanks to Khronos, Vulkan Specification, "Synchronization and Cache Control":
    // order the transfer write between physical passes, then make it visible to the host.
    // https://docs.vulkan.org/spec/latest/chapters/synchronization.html
    vkCmdPipelineBarrier(command,
                         VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                         VK_PIPELINE_STAGE_TRANSFER_BIT,
                         0,
                         0,
                         nullptr,
                         0,
                         nullptr,
                         0,
                         nullptr);
    vkCmdFillBuffer(command, inoutMarker.Buffer, 0, sizeof(uint32), inoutMarker.Count);
    const VkBufferMemoryBarrier visibility
    {
        .sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER,
        .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
        .dstAccessMask = VK_ACCESS_HOST_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .buffer = inoutMarker.Buffer,
        .size = sizeof(uint32),
    };
    vkCmdPipelineBarrier(command,
                         VK_PIPELINE_STAGE_TRANSFER_BIT,
                         VK_PIPELINE_STAGE_ALL_COMMANDS_BIT | VK_PIPELINE_STAGE_HOST_BIT,
                         0,
                         0,
                         nullptr,
                         1,
                         &visibility,
                         0,
                         nullptr);
}

uint32 ReadVulkanPassMarker(const VulkanPassMarker& marker, GpuDebugName& outLabel) noexcept
{
    if (marker.Submission == 0 || marker.MappedOrNull == nullptr)
    {
        return 0;
    }
    // Vulkan does not define the contents of mapped device memory after device loss.
    const uint32 value = *marker.MappedOrNull;
    if (value == 0 || value > marker.Count)
    {
        return 0;
    }
    for (uint32 index = 0; index < marker.RunCount; ++index)
    {
        if (value <= marker.Runs[index].LastPass)
        {
            outLabel = marker.Runs[index].Label;
            return value;
        }
    }
    return 0;
}

bool SupportsVulkanDeviceFault(VkPhysicalDevice physical) noexcept
{
    VkPhysicalDeviceFaultFeaturesEXT fault
    {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FAULT_FEATURES_EXT,
    };
    VkPhysicalDeviceFeatures2 features
    {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2,
        .pNext = &fault,
    };
    vkGetPhysicalDeviceFeatures2(physical, &features);
    return fault.deviceFault == VK_TRUE;
}

void LogVulkanDeviceFault(VkDevice device, PFN_vkGetDeviceFaultInfoEXT getFaultInfo) noexcept
{
    // Thanks to Khronos, “vkGetDeviceFaultInfoEXT” in Vulkan Specification, Debugging:
    // query sizes after the loss, then request a bounded prefix. Omit the optional vendor binary.
    // https://docs.vulkan.org/refpages/latest/refpages/source/vkGetDeviceFaultInfoEXT.html
    VkDeviceFaultCountsEXT counts
    {
        .sType = VK_STRUCTURE_TYPE_DEVICE_FAULT_COUNTS_EXT,
    };
    VkResult result = getFaultInfo(device, &counts, nullptr);
    if (result != VK_SUCCESS)
    {
        LUDUS_LOG_ERROR(LOG_RHI, "Vulkan device fault counts unavailable ({})", static_cast<int32>(result));
        return;
    }
    const uint32 availableAddresses = counts.addressInfoCount;
    const uint32 availableVendorRecords = counts.vendorInfoCount;
    counts.addressInfoCount =
        availableAddresses < MAX_FAULT_ADDRESS_RECORDS ? availableAddresses : MAX_FAULT_ADDRESS_RECORDS;
    counts.vendorInfoCount =
        availableVendorRecords < MAX_FAULT_VENDOR_RECORDS ? availableVendorRecords : MAX_FAULT_VENDOR_RECORDS;
    counts.vendorBinarySize = 0;

    StaticArray<VkDeviceFaultAddressInfoEXT, MAX_FAULT_ADDRESS_RECORDS> addresses{};
    StaticArray<VkDeviceFaultVendorInfoEXT, MAX_FAULT_VENDOR_RECORDS> vendorRecords{};
    VkDeviceFaultInfoEXT fault
    {
        .sType = VK_STRUCTURE_TYPE_DEVICE_FAULT_INFO_EXT,
        .pAddressInfos = counts.addressInfoCount == 0 ? nullptr : addresses.GetData(),
        .pVendorInfos = counts.vendorInfoCount == 0 ? nullptr : vendorRecords.GetData(),
    };
    result = getFaultInfo(device, &counts, &fault);
    if (result != VK_SUCCESS && result != VK_INCOMPLETE)
    {
        LUDUS_LOG_ERROR(LOG_RHI, "Vulkan device fault records unavailable ({})", static_cast<int32>(result));
        return;
    }
    LUDUS_LOG_ERROR(LOG_RHI,
                    "Vulkan device fault: '{}' (native report, no pass label)",
                    ReadFaultDescription(fault.description));
    for (uint32 index = 0; index < counts.addressInfoCount && index < addresses.GetSize(); ++index)
    {
        const VkDeviceFaultAddressInfoEXT& address = addresses[index];
        LUDUS_LOG_ERROR(LOG_RHI,
                        "Vulkan fault address 0x{:x}, precision {}, type {}",
                        address.reportedAddress,
                        address.addressPrecision,
                        static_cast<int32>(address.addressType));
    }
    for (uint32 index = 0; index < counts.vendorInfoCount && index < vendorRecords.GetSize(); ++index)
    {
        const VkDeviceFaultVendorInfoEXT& vendor = vendorRecords[index];
        LUDUS_LOG_ERROR(LOG_RHI,
                        "Vulkan fault vendor record '{}' code 0x{:x}, data 0x{:x}",
                        ReadFaultDescription(vendor.description),
                        vendor.vendorFaultCode,
                        vendor.vendorFaultData);
    }
    LUDUS_LOG_ERROR(LOG_RHI,
                    "Vulkan fault records logged: addresses {}/{}, vendor {}/{}",
                    counts.addressInfoCount,
                    availableAddresses,
                    counts.vendorInfoCount,
                    availableVendorRecords);
}
} // namespace ludus::graphics::rhi::backend

#endif
