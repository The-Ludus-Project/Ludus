#include "internal/window_surface_vulkan.h"

#include <ludus/foundation/containers/static_array.hpp>

#include <catch2/catch_test_macros.hpp>

namespace
{
using namespace ludus;
namespace backend = graphics::rhi::backend;
} // namespace

TEST_CASE("A turned display keeps its swapchain images upright", "[rhi][vulkan]")
{
    // Android advertises every rotation and reports the display's as current.
    constexpr VkSurfaceTransformFlagsKHR ALL_ROTATIONS =
        VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR | VK_SURFACE_TRANSFORM_ROTATE_90_BIT_KHR |
        VK_SURFACE_TRANSFORM_ROTATE_180_BIT_KHR | VK_SURFACE_TRANSFORM_ROTATE_270_BIT_KHR;
    constexpr foundation::usize ROTATION_COUNT = 4;
    constexpr foundation::StaticArray<VkSurfaceTransformFlagBitsKHR, ROTATION_COUNT> ROTATIONS{
        {
            VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR,
            VK_SURFACE_TRANSFORM_ROTATE_90_BIT_KHR,
            VK_SURFACE_TRANSFORM_ROTATE_180_BIT_KHR,
            VK_SURFACE_TRANSFORM_ROTATE_270_BIT_KHR,
        },
    };
    for (const VkSurfaceTransformFlagBitsKHR rotation : ROTATIONS)
    {
        VkSurfaceCapabilitiesKHR turned{};
        turned.supportedTransforms = ALL_ROTATIONS;
        turned.currentTransform = rotation;
        CHECK(backend::SelectSurfaceTransform(turned) == VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR);
    }
    // A driver without identity still gets a transform it accepts.
    VkSurfaceCapabilitiesKHR fixed{};
    fixed.supportedTransforms = VK_SURFACE_TRANSFORM_ROTATE_90_BIT_KHR;
    fixed.currentTransform = VK_SURFACE_TRANSFORM_ROTATE_90_BIT_KHR;
    CHECK(backend::SelectSurfaceTransform(fixed) == VK_SURFACE_TRANSFORM_ROTATE_90_BIT_KHR);
}

TEST_CASE("Only this build's window system with its handles has a native window", "[rhi][vulkan]")
{
    VkSurfaceKHR surface = VK_NULL_HANDLE;
    platform::NativeWindowInfo window;
    CHECK(backend::HasNativeWindow(window) == false);
    CHECK(backend::CreateWindowSurface(VK_NULL_HANDLE, window, surface) == VK_ERROR_EXTENSION_NOT_PRESENT);
    window.System = platform::WindowSystem::Wayland;
    CHECK(backend::HasNativeWindow(window) == false);
    // No tested build presents to an Activity, whatever handle it is given. The value is never dereferenced.
    window.System = platform::WindowSystem::Android;
    window.AndroidWindowOrNull = reinterpret_cast<ANativeWindow*>(&surface);
    CHECK(backend::HasNativeWindow(window) == false);
    CHECK(backend::CreateWindowSurface(VK_NULL_HANDLE, window, surface) == VK_ERROR_EXTENSION_NOT_PRESENT);
    CHECK(surface == VK_NULL_HANDLE);
}
