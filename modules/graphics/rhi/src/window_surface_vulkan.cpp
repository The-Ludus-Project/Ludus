#include "internal/window_surface_vulkan.h"

namespace ludus::graphics::rhi::backend
{
bool HasNativeWindow([[maybe_unused]] const platform::NativeWindowInfo& window) noexcept
{
#if defined(VK_USE_PLATFORM_WAYLAND_KHR)
    return window.System == platform::WindowSystem::Wayland && window.Display != nullptr && window.Surface != nullptr;
#elif defined(VK_USE_PLATFORM_ANDROID_KHR)
    return window.System == platform::WindowSystem::Android && window.AndroidWindowOrNull != nullptr;
#else
    return false;
#endif
}

VkResult CreateWindowSurface([[maybe_unused]] VkInstance instance,
                             const platform::NativeWindowInfo& window,
                             [[maybe_unused]] VkSurfaceKHR& outSurface) noexcept
{
    if (HasNativeWindow(window) == false)
    {
        return VK_ERROR_EXTENSION_NOT_PRESENT;
    }
#if defined(VK_USE_PLATFORM_WAYLAND_KHR)
    const VkWaylandSurfaceCreateInfoKHR info
    {
        .sType = VK_STRUCTURE_TYPE_WAYLAND_SURFACE_CREATE_INFO_KHR,
        .display = window.Display,
        .surface = window.Surface,
    };
    return vkCreateWaylandSurfaceKHR(instance, &info, nullptr, &outSurface);
#elif defined(VK_USE_PLATFORM_ANDROID_KHR)
    const VkAndroidSurfaceCreateInfoKHR info
    {
        .sType = VK_STRUCTURE_TYPE_ANDROID_SURFACE_CREATE_INFO_KHR,
        .window = window.AndroidWindowOrNull,
    };
    return vkCreateAndroidSurfaceKHR(instance, &info, nullptr, &outSurface);
#else
    return VK_ERROR_EXTENSION_NOT_PRESENT;
#endif
}

// Thanks to Google, "Handle device orientation with Vulkan pre-rotation" (Android Developers), for the relation of
// currentTransform, currentExtent and the compositor's rotation. Ludus does not pre-rotate its rendering, which costs
// a compositor pass on a turned display.
// https://developer.android.com/games/optimize/vulkan-prerotation
VkSurfaceTransformFlagBitsKHR SelectSurfaceTransform(const VkSurfaceCapabilitiesKHR& capabilities) noexcept
{
    return (capabilities.supportedTransforms & VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR) != 0
               ? VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR
               : capabilities.currentTransform;
}
} // namespace ludus::graphics::rhi::backend
