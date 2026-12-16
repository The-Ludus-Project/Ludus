#pragma once

#include "fixture.hpp"
#include "play_draw.hpp"
#include "surface_retirement.hpp"
#include "vulkan_device.hpp"

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/time/time.hpp>

#include <vulkan/vulkan.h>

struct ANativeWindow;

namespace ludus::graphics::rhi::mobile
{
class VulkanFixture final
{
public:
    explicit VulkanFixture(ReportGraphics report) noexcept;
    [[nodiscard]] bool Attach(ANativeWindow* window, uint64 generation, uint64 host) noexcept;
    void Detach(uint64 generation) noexcept;
    void Resize(uint64 generation) noexcept;
    void Resume() noexcept;
    void Measure(const PlayFrame& frame, uint64 preparationNanoseconds, bool shouldRequestTwoImages) noexcept;
    void Draw(const PlayFrame* frameOrNull = nullptr) noexcept;
    [[nodiscard]] bool CollectRetired() noexcept;
    void Finish() noexcept;

private:
    static constexpr usize IMAGE_CAPACITY = 16;
    enum class Flight : foundation::uint8
    {
        Idle,
        Acquiring,
        Rendering,
        Presenting
    };

    struct Image
    {
        VkImageView View = VK_NULL_HANDLE;
        VkFramebuffer Framebuffer = VK_NULL_HANDLE;
    };

    struct Surface
    {
        ANativeWindow* WindowOrNull = nullptr;
        VkSurfaceKHR Native = VK_NULL_HANDLE;
        VkSwapchainKHR Swapchain = VK_NULL_HANDLE;
        VkExtent2D Extent{};
        VkSurfaceTransformFlagBitsKHR Transform = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
        VkRenderPass Pass = VK_NULL_HANDLE;
        VkPipelineLayout PipelineLayout = VK_NULL_HANDLE;
        VkPipeline Pipeline = VK_NULL_HANDLE;
        VkPipeline PlayPipeline = VK_NULL_HANDLE;
        VkCommandPool CommandPool = VK_NULL_HANDLE;
        VkCommandBuffer Commands = VK_NULL_HANDLE;
        VkQueryPool Timestamps = VK_NULL_HANDLE;
        uint64 SubmittedFrame = 0;
        VkFence AcquireFence = VK_NULL_HANDLE;
        VkFence RenderFence = VK_NULL_HANDLE;
        VkFence PresentFence = VK_NULL_HANDLE;
        VkSemaphore Rendered = VK_NULL_HANDLE;
        foundation::core::StaticArray<Image, IMAGE_CAPACITY> Images{};
        uint64 Generation = 0;
        uint64 Host = 0;
        uint64 SwapchainGeneration = 0;
        foundation::time::Timestamp RetiredAt{};
        foundation::time::Timestamp CheckGeometryUntil{};
        foundation::time::Timestamp LastGeometryCheck{};
        uint32 AcquiredImage = 0;
        Flight Pending = Flight::Idle;
        bool ShouldResize = false;
        bool HasFailed = false;
        bool HasPendingNotice = false;
        bool HasPresentedClear = false;
        bool HasPresentedTriangle = false;
    };

    [[nodiscard]] bool bindWindow(Surface& inoutSurface) noexcept;
    [[nodiscard]] bool createSwapchain(Surface& inoutSurface) noexcept;
    [[nodiscard]] bool createTargets(Surface& inoutSurface, VkFormat format, uint32 imageCount) const noexcept;
    [[nodiscard]] bool createCommands(Surface& inoutSurface) const noexcept;
    [[nodiscard]] bool collectFlight(Surface& inoutSurface, uint64 timeout = 0) noexcept;
    [[nodiscard]] bool observeResult(Surface& inoutSurface, VkResult result, const char* operation) noexcept;
    void scheduleGeometryCheck(Surface& inoutSurface) const noexcept;
    void checkGeometry(Surface& inoutSurface) noexcept;
    void drawSurface(Surface& inoutSurface, const PlayFrame* frameOrNull) noexcept;
    void submit(Surface& inoutSurface, const PlayFrame* frameOrNull) noexcept;
    void releaseSwapchain(Surface& inoutSurface) const noexcept;
    void releaseSurface(Surface& inoutSurface) const noexcept;
    void report(const Surface& surface, const char* event, const char* detail = "", uint64 value = 0) const noexcept;

    ReportGraphics mReport;
    SurfaceRetirement mRetirement;
    foundation::core::StaticArray<Surface, SurfaceRetirement::CAPACITY> mSurfaces{};
    VulkanDevice mContext{};
    uint64 mLastSwapchain = 0;
    uint64 mLastPlayRevision = 0;
    uint64 mFrame = 0;
    uint64 mDrawStart = 0;
    uint64 mPreparation = 0;
    uint64 mAcquireWait = 0;
    bool mIsMeasuring = false;
    bool mShouldRequestTwoImages = false;
    bool mHasDeviceLost = false;
};
} // namespace ludus::graphics::rhi::mobile
