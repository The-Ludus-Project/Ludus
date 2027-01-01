#pragma once

#include <ludus/foundation/base/core.h>

#include <ludus/platform/native_window.h>

#include <volk.h>

// The native window surface of this build's Vulkan backend: Wayland on Linux, an Activity's window on Android. A build
// with neither is headless and has no window surface extension.
#if defined(VK_USE_PLATFORM_WAYLAND_KHR)
#    define LUDUS_RHI_WINDOW_SURFACE_EXTENSION VK_KHR_WAYLAND_SURFACE_EXTENSION_NAME
#elif defined(VK_USE_PLATFORM_ANDROID_KHR)
#    define LUDUS_RHI_WINDOW_SURFACE_EXTENSION VK_KHR_ANDROID_SURFACE_EXTENSION_NAME
#endif

namespace ludus::graphics::rhi::backend
{
/// Whether the window carries the native handles this build can present to.
[[nodiscard]] bool HasNativeWindow(const platform::NativeWindowInfo& window) noexcept;
/// Create the Vulkan surface of a window for which HasNativeWindow is true. The window's handles stay borrowed.
/// @return VK_ERROR_EXTENSION_NOT_PRESENT without a native window; outSurface is then unchanged.
[[nodiscard]] VkResult
CreateWindowSurface(VkInstance instance, const platform::NativeWindowInfo& window, VkSurfaceKHR& outSurface) noexcept;
/// The orientation to declare for swapchain images, which Ludus always draws upright in the window's own orientation.
///
/// A turned Android display reports its rotation as currentTransform while currentExtent already follows the window.
/// Declaring that rotation would show an upright image sideways, so identity leaves the turn to the compositor.
[[nodiscard]] VkSurfaceTransformFlagBitsKHR
SelectSurfaceTransform(const VkSurfaceCapabilitiesKHR& capabilities) noexcept;
} // namespace ludus::graphics::rhi::backend
