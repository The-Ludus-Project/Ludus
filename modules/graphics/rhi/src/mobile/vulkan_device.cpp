#include "vulkan_device.hpp"

#include <ludus/foundation/containers/static_array.hpp>

#include <string_view>

namespace ludus::graphics::rhi::mobile
{
namespace
{
using foundation::core::StaticArray;
constexpr uint32 EXTENSION_CAPACITY = 512;
constexpr uint32 DEVICE_CAPACITY = 16;
constexpr uint32 QUEUE_CAPACITY = 64;
using Extensions = StaticArray<VkExtensionProperties, EXTENSION_CAPACITY>;

bool HasExtension(const Extensions& extensions, uint32 count, std::string_view name) noexcept
{
    for (uint32 index = 0; index < count; ++index)
    {
        if (extensions[index].extensionName == name)
        {
            return true;
        }
    }
    return false;
}

uint32 FindPresentQueue(VkPhysicalDevice physical, VkSurfaceKHR surface, uint32& outTimestampBits) noexcept
{
    StaticArray<VkQueueFamilyProperties, QUEUE_CAPACITY> queues{};
    uint32 count = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, nullptr);
    if (count > QUEUE_CAPACITY)
    {
        return QUEUE_CAPACITY;
    }
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, queues.GetData());
    for (uint32 index = 0; index < count; ++index)
    {
        VkBool32 isSupported = VK_FALSE;
#if defined(LUDUS_MOBILE_DRIVER_CHECKS)
        if ((queues[index].queueFlags & VK_QUEUE_COMPUTE_BIT) == 0)
        {
            continue;
        }
#endif
        if ((queues[index].queueFlags & VK_QUEUE_GRAPHICS_BIT) != 0 &&
            vkGetPhysicalDeviceSurfaceSupportKHR(physical, index, surface, &isSupported) == VK_SUCCESS &&
            isSupported == VK_TRUE)
        {
            outTimestampBits = queues[index].timestampValidBits;
            return index;
        }
    }
    return QUEUE_CAPACITY;
}

bool CreateDeviceForSurface(ReportGraphics report,
                            VkPhysicalDevice physical,
                            VkSurfaceKHR surface,
                            VulkanDevice& inoutContext) noexcept
{
    VkPhysicalDeviceProperties properties{};
    vkGetPhysicalDeviceProperties(physical, &properties);
    if (properties.apiVersion < VK_API_VERSION_1_1)
    {
        report({"unsupported", 0, 0, "Vulkan 1.1", properties.apiVersion});
        return false;
    }
    Extensions extensions{};
    uint32 count = EXTENSION_CAPACITY;
    if (vkEnumerateDeviceExtensionProperties(physical, nullptr, &count, extensions.GetData()) != VK_SUCCESS)
    {
        report({"unsupported", 0, 0, "device-extension enumeration"});
        return false;
    }
    const bool hasSwapchain = HasExtension(extensions, count, VK_KHR_SWAPCHAIN_EXTENSION_NAME);
    const bool hasMaintenance = HasExtension(extensions, count, VK_EXT_SWAPCHAIN_MAINTENANCE_1_EXTENSION_NAME);
    VkPhysicalDeviceSwapchainMaintenance1FeaturesEXT maintenance
    {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SWAPCHAIN_MAINTENANCE_1_FEATURES_EXT,
    };
    if (hasMaintenance == true)
    {
        VkPhysicalDeviceFeatures2 features
        {
            .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2,
            .pNext = &maintenance,
        };
        vkGetPhysicalDeviceFeatures2(physical, &features);
    }
    report({"driver",
            0,
            0,
            properties.deviceName,
            properties.driverVersion,
            properties.apiVersion,
            properties.vendorID,
            properties.deviceID});
    report({"retirement-capability",
            0,
            0,
            VK_EXT_SWAPCHAIN_MAINTENANCE_1_EXTENSION_NAME,
            hasMaintenance ? 1U : 0U,
            maintenance.swapchainMaintenance1});
    switch (SelectRetirementSupport(true, hasMaintenance, maintenance.swapchainMaintenance1 == VK_TRUE))
    {
        case RetirementSupport::PresentFence:
            break;
        case RetirementSupport::MissingFeature:
            report({"unsupported", 0, 0, "swapchainMaintenance1 feature bit"});
            return false;
        default:
            report({"unsupported", 0, 0, VK_EXT_SWAPCHAIN_MAINTENANCE_1_EXTENSION_NAME});
            return false;
    }
    if (hasSwapchain == false)
    {
        report({"unsupported", 0, 0, VK_KHR_SWAPCHAIN_EXTENSION_NAME});
        return false;
    }
    const uint32 family = FindPresentQueue(physical, surface, inoutContext.TimestampBits);
    if (family == QUEUE_CAPACITY)
    {
        report({"unsupported", 0, 0, "combined graphics/present queue"});
        return false;
    }
    constexpr foundation::float32 PRIORITY = 1.0F;
    const VkDeviceQueueCreateInfo queue
    {
        .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
        .queueFamilyIndex = family,
        .queueCount = 1,
        .pQueuePriorities = &PRIORITY,
    };
    constexpr StaticArray<const char*, 2> DEVICE_EXTENSIONS{VK_KHR_SWAPCHAIN_EXTENSION_NAME,
                                                            VK_EXT_SWAPCHAIN_MAINTENANCE_1_EXTENSION_NAME};
    const VkDeviceCreateInfo info
    {
        .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
        .pNext = &maintenance,
        .queueCreateInfoCount = 1,
        .pQueueCreateInfos = &queue,
        .enabledExtensionCount = static_cast<uint32>(DEVICE_EXTENSIONS.GetSize()),
        .ppEnabledExtensionNames = DEVICE_EXTENSIONS.GetData(),
    };
    const VkResult result = vkCreateDevice(physical, &info, nullptr, &inoutContext.Device);
    if (result != VK_SUCCESS)
    {
        report({"unsupported", 0, 0, "vkCreateDevice", 0, 0, 0, 0, result});
        return false;
    }
    inoutContext.Physical = physical;
    inoutContext.QueueFamily = family;
    inoutContext.TimestampPeriod = properties.limits.timestampPeriod;
    vkGetDeviceQueue(inoutContext.Device, family, 0, &inoutContext.Queue);
    report({"retirement-enabled", 0, 0, "EXT present fence", 1});
    return true;
}
} // namespace

bool CreateAndroidInstance(ReportGraphics report, VulkanDevice& inoutContext) noexcept
{
    Extensions available{};
    uint32 count = EXTENSION_CAPACITY;
    if (vkEnumerateInstanceExtensionProperties(nullptr, &count, available.GetData()) != VK_SUCCESS)
    {
        report({"unsupported", 0, 0, "instance-extension enumeration"});
        return false;
    }
    constexpr uint32 INSTANCE_EXTENSION_COUNT = 4;
    constexpr StaticArray<const char*, INSTANCE_EXTENSION_COUNT> REQUIRED_EXTENSIONS{
        VK_KHR_SURFACE_EXTENSION_NAME,
        VK_KHR_ANDROID_SURFACE_EXTENSION_NAME,
        VK_KHR_GET_SURFACE_CAPABILITIES_2_EXTENSION_NAME,
        VK_EXT_SURFACE_MAINTENANCE_1_EXTENSION_NAME,
    };
    for (const char* name : REQUIRED_EXTENSIONS)
    {
        if (HasExtension(available, count, name) == false)
        {
            report({"unsupported", 0, 0, name});
            return false;
        }
    }
    const VkApplicationInfo application
    {
        .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
        .pApplicationName = "Ludus Mobile",
        .apiVersion = VK_API_VERSION_1_1,
    };
    const VkInstanceCreateInfo info
    {
        .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
        .pApplicationInfo = &application,
        .enabledExtensionCount = INSTANCE_EXTENSION_COUNT,
        .ppEnabledExtensionNames = REQUIRED_EXTENSIONS.GetData(),
    };
    const VkResult result = vkCreateInstance(&info, nullptr, &inoutContext.Instance);
    if (result != VK_SUCCESS)
    {
        report({"unsupported", 0, 0, "vkCreateInstance", 0, 0, 0, 0, result});
    }
    return result == VK_SUCCESS;
}

bool CreateAndroidDevice(ReportGraphics report, VkSurfaceKHR surface, VulkanDevice& inoutContext) noexcept
{
    StaticArray<VkPhysicalDevice, DEVICE_CAPACITY> physicalDevices{};
    uint32 count = DEVICE_CAPACITY;
    const VkResult result = vkEnumeratePhysicalDevices(inoutContext.Instance, &count, physicalDevices.GetData());
    if (result != VK_SUCCESS || count == 0)
    {
        report({"unsupported", 0, 0, "physical-device enumeration", count, 0, 0, 0, result});
        return false;
    }
    for (uint32 index = 0; index < count; ++index)
    {
        if (CreateDeviceForSurface(report, physicalDevices[index], surface, inoutContext) == true)
        {
            return true;
        }
    }
    return false;
}
} // namespace ludus::graphics::rhi::mobile
