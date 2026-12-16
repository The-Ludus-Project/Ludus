#include "vulkan_fixture.hpp"

#include "vulkan_targets.hpp"

#include <android/native_window.h>

namespace ludus::graphics::rhi::mobile
{
#if defined(LUDUS_MOBILE_DRIVER_CHECKS)
namespace qualification
{
bool CheckVulkanDriver(const VulkanDevice& context, ReportGraphics report) noexcept;
}
#endif
namespace
{
using foundation::uint32;
using foundation::core::StaticArray;
namespace time = foundation::time;

constexpr time::Duration RETIREMENT_BUDGET = time::Seconds(2);
constexpr time::Duration GEOMETRY_SETTLE_BUDGET = time::Seconds(1);
constexpr uint64 GEOMETRY_CHECK_INTERVAL_MILLISECONDS = 50;
constexpr time::Duration GEOMETRY_CHECK_INTERVAL = time::Milliseconds(GEOMETRY_CHECK_INTERVAL_MILLISECONDS);
constexpr uint32 NO_FIXED_EXTENT = ~uint32{0};
constexpr uint32 TRIANGLE_VERTICES = 3;
constexpr uint32 TIMESTAMP_COUNT = 2;
constexpr uint32 TIMESTAMP_WIDTH = 64;
constexpr uint32 FORMAT_CAPACITY = 64;
constexpr uint32 DESIRED_IMAGES = LUDUS_MOBILE_FIFO_TWO_IMAGES == 1 ? FIFO_CONTROL_IMAGES : FIFO_BASELINE_IMAGES;
constexpr VkClearValue CLEAR_COLOR{{{0.04F, 0.13F, 0.23F, 1.0F}}};

uint32 ClampExtent(uint32 value, uint32 minimum, uint32 maximum) noexcept
{
    const uint32 constrained = value < minimum ? minimum : value;
    return constrained > maximum ? maximum : constrained;
}

VkSurfaceFormatKHR GetColorFormat(VkPhysicalDevice physical, VkSurfaceKHR surface) noexcept
{
    StaticArray<VkSurfaceFormatKHR, FORMAT_CAPACITY> formats{};
    uint32 count = FORMAT_CAPACITY;
    if (vkGetPhysicalDeviceSurfaceFormatsKHR(physical, surface, &count, formats.GetData()) == VK_SUCCESS)
    {
        for (uint32 index = 0; index < count; ++index)
        {
            const VkSurfaceFormatKHR format = formats[index];
            if (format.colorSpace != VK_COLOR_SPACE_SRGB_NONLINEAR_KHR)
            {
                continue;
            }
            switch (format.format)
            {
                case VK_FORMAT_UNDEFINED:
                    return {VK_FORMAT_R8G8B8A8_UNORM, format.colorSpace};
                case VK_FORMAT_R8G8B8A8_UNORM:
                case VK_FORMAT_B8G8R8A8_UNORM:
                case VK_FORMAT_R8G8B8A8_SRGB:
                case VK_FORMAT_B8G8R8A8_SRGB:
                    return format;
                default:
                    break;
            }
        }
    }
    return {};
}

VkCompositeAlphaFlagBitsKHR SelectAlpha(VkCompositeAlphaFlagsKHR supported) noexcept
{
    constexpr usize ALPHA_MODE_COUNT = 4;
    constexpr StaticArray<VkCompositeAlphaFlagBitsKHR, ALPHA_MODE_COUNT> MODES{
        VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR,
        VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR,
        VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR,
        VK_COMPOSITE_ALPHA_POST_MULTIPLIED_BIT_KHR,
    };
    for (const VkCompositeAlphaFlagBitsKHR mode : MODES)
    {
        if ((supported & mode) != 0)
        {
            return mode;
        }
    }
    return VK_COMPOSITE_ALPHA_FLAG_BITS_MAX_ENUM_KHR;
}

VkExtent2D SelectExtent(const VkSurfaceCapabilitiesKHR& capabilities, ANativeWindow* window) noexcept
{
    if (capabilities.currentExtent.width != NO_FIXED_EXTENT)
    {
        return capabilities.currentExtent;
    }
    const foundation::int32 width = ANativeWindow_getWidth(window);
    const foundation::int32 height = ANativeWindow_getHeight(window);
    if (width <= 0 || height <= 0)
    {
        return {};
    }
    return {
        ClampExtent(static_cast<uint32>(width), capabilities.minImageExtent.width, capabilities.maxImageExtent.width),
        ClampExtent(static_cast<uint32>(height),
                    capabilities.minImageExtent.height,
                    capabilities.maxImageExtent.height)};
}

bool IsPresentEnqueued(VkResult result) noexcept
{
    // Vulkan specifies that OUT_OF_DATE and SURFACE_LOST still enqueue the
    // queue operations, including the wait on the rendering semaphore.
    return result == VK_SUCCESS || result == VK_SUBOPTIMAL_KHR || result == VK_ERROR_OUT_OF_DATE_KHR ||
           result == VK_ERROR_SURFACE_LOST_KHR;
}
} // namespace

VulkanFixture::VulkanFixture(ReportGraphics report) noexcept : mReport(report) {}

bool VulkanFixture::Attach(ANativeWindow* window, uint64 generation, uint64 host) noexcept
{
    const usize slot = mRetirement.Attach(generation);
    if (slot == SurfaceRetirement::NO_SLOT)
    {
        return false;
    }
    ANativeWindow_acquire(window);
    Surface& surface = mSurfaces[slot];
    surface.WindowOrNull = window;
    surface.Generation = generation;
    surface.Host = host;
    report(surface, "lease-acquired");
    return true;
}

void VulkanFixture::Detach(uint64 generation) noexcept
{
    const usize slot = mRetirement.Detach(generation);
    if (slot != SurfaceRetirement::NO_SLOT)
    {
        Surface& surface = mSurfaces[slot];
        surface.RetiredAt = time::Now();
        (void)collectFlight(surface);
        const char* work = "idle";
        switch (surface.Pending)
        {
            case Flight::Acquiring:
                work = "acquire-fence";
                break;
            case Flight::Rendering:
                work = "render-fence";
                break;
            case Flight::Presenting:
                work = "present-fence";
                break;
            case Flight::Idle:
                break;
        }
        report(surface, "retire-begin", work);
    }
}

void VulkanFixture::Resize(uint64 generation) noexcept
{
    const usize slot = mRetirement.GetActive();
    if (slot != SurfaceRetirement::NO_SLOT && mSurfaces[slot].Generation == generation)
    {
        scheduleGeometryCheck(mSurfaces[slot]);
    }
}

void VulkanFixture::scheduleGeometryCheck(Surface& inoutSurface) const noexcept
{
    // On the Galaxy, a window command can precede the Vulkan surface extent
    // update. Also check on VK_SUBOPTIMAL_KHR, as recommended by Android:
    // https://developer.android.com/games/optimize/vulkan-prerotation
    (void)time::TryAdd(time::Now(), GEOMETRY_SETTLE_BUDGET, inoutSurface.CheckGeometryUntil);
}

void VulkanFixture::checkGeometry(Surface& inoutSurface) noexcept
{
    const time::Timestamp now = time::Now();
    if (inoutSurface.Swapchain == VK_NULL_HANDLE || inoutSurface.WindowOrNull == nullptr ||
        inoutSurface.ShouldResize == true || now.Nanoseconds > inoutSurface.CheckGeometryUntil.Nanoseconds ||
        now.Nanoseconds - inoutSurface.LastGeometryCheck.Nanoseconds < GEOMETRY_CHECK_INTERVAL.Nanoseconds)
    {
        return;
    }
    inoutSurface.LastGeometryCheck = now;
    VkSurfaceCapabilitiesKHR capabilities{};
    if (observeResult(inoutSurface,
                      vkGetPhysicalDeviceSurfaceCapabilitiesKHR(mContext.Physical, inoutSurface.Native, &capabilities),
                      "query resize capabilities") == true)
    {
        const VkExtent2D extent = SelectExtent(capabilities, inoutSurface.WindowOrNull);
        inoutSurface.ShouldResize = extent.width != inoutSurface.Extent.width ||
                                    extent.height != inoutSurface.Extent.height ||
                                    capabilities.currentTransform != inoutSurface.Transform;
    }
}

void VulkanFixture::Resume() noexcept
{
    const usize slot = mRetirement.GetActive();
    if (slot != SurfaceRetirement::NO_SLOT)
    {
        Surface& surface = mSurfaces[slot];
        surface.HasPresentedClear = false;
        surface.HasPresentedTriangle = false;
    }
}

void VulkanFixture::report(const Surface& surface, const char* event, const char* detail, uint64 value) const noexcept
{
    mReport({event, surface.Generation, surface.SwapchainGeneration, detail, value, 0, 0, 0, 0, surface.Host});
}

bool VulkanFixture::observeResult(Surface& inoutSurface, VkResult result, const char* operation) noexcept
{
    if (result == VK_SUBOPTIMAL_KHR)
    {
        scheduleGeometryCheck(inoutSurface);
        return true;
    }
    if (result == VK_SUCCESS)
    {
        return true;
    }
    if (result == VK_NOT_READY || result == VK_TIMEOUT)
    {
        return false;
    }
    mReport({"vulkan-status",
             inoutSurface.Generation,
             inoutSurface.SwapchainGeneration,
             operation,
             0,
             0,
             0,
             0,
             result,
             inoutSurface.Host});
    if (result == VK_ERROR_OUT_OF_DATE_KHR)
    {
        inoutSurface.ShouldResize = true;
    }
    else
    {
        mHasDeviceLost = mHasDeviceLost == true || result == VK_ERROR_DEVICE_LOST;
        inoutSurface.HasFailed = true;
    }
    return false;
}

bool VulkanFixture::bindWindow(Surface& inoutSurface) noexcept
{
    if (mContext.Instance == VK_NULL_HANDLE && CreateAndroidInstance(mReport, mContext) == false)
    {
        return false;
    }
    const VkAndroidSurfaceCreateInfoKHR info
    {
        .sType = VK_STRUCTURE_TYPE_ANDROID_SURFACE_CREATE_INFO_KHR,
        .window = inoutSurface.WindowOrNull,
    };
    if (observeResult(inoutSurface,
                      vkCreateAndroidSurfaceKHR(mContext.Instance, &info, nullptr, &inoutSurface.Native),
                      "vkCreateAndroidSurfaceKHR") == false)
    {
        return false;
    }
    if (mContext.Device == VK_NULL_HANDLE)
    {
        if (CreateAndroidDevice(mReport, inoutSurface.Native, mContext) == false)
        {
            return false;
        }
#if defined(LUDUS_MOBILE_DRIVER_CHECKS)
        return qualification::CheckVulkanDriver(mContext, mReport);
#else
        return true;
#endif
    }
    VkBool32 isSupported = VK_FALSE;
    return observeResult(inoutSurface,
                         vkGetPhysicalDeviceSurfaceSupportKHR(mContext.Physical,
                                                              mContext.QueueFamily,
                                                              inoutSurface.Native,
                                                              &isSupported),
                         "vkGetPhysicalDeviceSurfaceSupportKHR") &&
           isSupported == VK_TRUE;
}

bool VulkanFixture::createSwapchain(Surface& inoutSurface) noexcept
{
    VkSurfaceCapabilitiesKHR capabilities{};
    if (observeResult(inoutSurface,
                      vkGetPhysicalDeviceSurfaceCapabilitiesKHR(mContext.Physical, inoutSurface.Native, &capabilities),
                      "vkGetPhysicalDeviceSurfaceCapabilitiesKHR") == false)
    {
        return false;
    }
    if (inoutSurface.WindowOrNull == nullptr)
    {
        return false;
    }
    inoutSurface.Extent = SelectExtent(capabilities, inoutSurface.WindowOrNull);
    inoutSurface.Transform = capabilities.currentTransform;
    if (inoutSurface.Extent.width == 0 || inoutSurface.Extent.height == 0)
    {
        return false;
    }
    const uint32 desired = mShouldRequestTwoImages == true ? FIFO_CONTROL_IMAGES : DESIRED_IMAGES;
    const uint32 requested = SelectFifoImageCount(desired, {capabilities.minImageCount, capabilities.maxImageCount});
    const VkSurfaceFormatKHR format = GetColorFormat(mContext.Physical, inoutSurface.Native);
    const VkCompositeAlphaFlagBitsKHR alpha = SelectAlpha(capabilities.supportedCompositeAlpha);
    if (requested > IMAGE_CAPACITY || format.format == VK_FORMAT_UNDEFINED ||
        alpha == VK_COMPOSITE_ALPHA_FLAG_BITS_MAX_ENUM_KHR ||
        (capabilities.supportedUsageFlags & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) == 0)
    {
        inoutSurface.HasFailed = true;
        report(inoutSurface, "unsupported", "surface format, alpha, color attachment or image capacity", requested);
        return false;
    }
    // GameActivity touch coordinates and the fixture draw list already use
    // the window orientation. Leave display rotation to the compositor.
    if ((capabilities.supportedTransforms & VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR) == 0)
    {
        inoutSurface.HasFailed = true;
        report(inoutSurface, "unsupported", "Identity surface transform. Use a compatible Android Vulkan device.");
        return false;
    }
    const VkSwapchainCreateInfoKHR info
    {
        .sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR,
        .surface = inoutSurface.Native,
        .minImageCount = requested,
        .imageFormat = format.format,
        .imageColorSpace = format.colorSpace,
        .imageExtent = inoutSurface.Extent,
        .imageArrayLayers = 1,
        .imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT,
        .imageSharingMode = VK_SHARING_MODE_EXCLUSIVE,
        .preTransform = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR,
        .compositeAlpha = alpha,
        .presentMode = VK_PRESENT_MODE_FIFO_KHR,
        .clipped = VK_TRUE,
    };
    inoutSurface.ShouldResize = false;
    if (observeResult(inoutSurface,
                      vkCreateSwapchainKHR(mContext.Device, &info, nullptr, &inoutSurface.Swapchain),
                      "vkCreateSwapchainKHR") == false)
    {
        return false;
    }
    inoutSurface.SwapchainGeneration = ++mLastSwapchain;
    uint32 actual = 0;
    if (observeResult(inoutSurface,
                      vkGetSwapchainImagesKHR(mContext.Device, inoutSurface.Swapchain, &actual, nullptr),
                      "vkGetSwapchainImagesKHR(count)") == false)
    {
        return false;
    }
    mReport({"swapchain",
             inoutSurface.Generation,
             inoutSurface.SwapchainGeneration,
             "FIFO",
             capabilities.minImageCount,
             capabilities.maxImageCount,
             requested,
             actual});
    mReport({"geometry",
             inoutSurface.Generation,
             inoutSurface.SwapchainGeneration,
             "currentTransform",
             inoutSurface.Extent.width,
             inoutSurface.Extent.height,
             capabilities.currentTransform,
             desired});
    if (mIsMeasuring == true && mContext.TimestampBits != 0)
    {
        const VkQueryPoolCreateInfo queries
        {
            .sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO,
            .queryType = VK_QUERY_TYPE_TIMESTAMP,
            .queryCount = TIMESTAMP_COUNT,
        };
        if (vkCreateQueryPool(mContext.Device, &queries, nullptr, &inoutSurface.Timestamps) != VK_SUCCESS)
        {
            inoutSurface.Timestamps = VK_NULL_HANDLE;
            report(inoutSurface, "timing-unavailable", "GPU timestamps. Capture with a device profiler.");
        }
    }
    if (actual == 0 || actual > IMAGE_CAPACITY || createTargets(inoutSurface, format.format, actual) == false ||
        createCommands(inoutSurface) == false)
    {
        inoutSurface.HasFailed = true;
        report(inoutSurface, "unsupported", "swapchain image count or target allocation", actual);
        return false;
    }
    return true;
}

bool VulkanFixture::createTargets(Surface& inoutSurface, VkFormat format, uint32 imageCount) const noexcept
{
    StaticArray<VkImage, IMAGE_CAPACITY> images{};
    if (vkGetSwapchainImagesKHR(mContext.Device, inoutSurface.Swapchain, &imageCount, images.GetData()) != VK_SUCCESS)
    {
        return false;
    }
    const VkAttachmentDescription color
    {
        .format = format,
        .samples = VK_SAMPLE_COUNT_1_BIT,
        .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
        .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
        .stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE,
        .stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
        .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
        .finalLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
    };
    const VkAttachmentReference reference{ .attachment = 0, .layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL };
    const VkSubpassDescription subpass
    {
        .pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS,
        .colorAttachmentCount = 1,
        .pColorAttachments = &reference,
    };
    const VkRenderPassCreateInfo pass
    {
        .sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO,
        .attachmentCount = 1,
        .pAttachments = &color,
        .subpassCount = 1,
        .pSubpasses = &subpass,
    };
    if (vkCreateRenderPass(mContext.Device, &pass, nullptr, &inoutSurface.Pass) != VK_SUCCESS)
    {
        return false;
    }
    for (uint32 index = 0; index < imageCount; ++index)
    {
        Image& image = inoutSurface.Images[index];
        const VkImageViewCreateInfo view
        {
            .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
            .image = images[index],
            .viewType = VK_IMAGE_VIEW_TYPE_2D,
            .format = format,
            .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1},
        };
        if (vkCreateImageView(mContext.Device, &view, nullptr, &image.View) != VK_SUCCESS)
        {
            return false;
        }
        const VkFramebufferCreateInfo framebuffer
        {
            .sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO,
            .renderPass = inoutSurface.Pass,
            .attachmentCount = 1,
            .pAttachments = &image.View,
            .width = inoutSurface.Extent.width,
            .height = inoutSurface.Extent.height,
            .layers = 1,
        };
        if (vkCreateFramebuffer(mContext.Device, &framebuffer, nullptr, &image.Framebuffer) != VK_SUCCESS)
        {
            return false;
        }
    }
    if constexpr (LUDUS_MOBILE_CLEAR_ONLY == 1)
    {
        return true;
    }
    const VkPushConstantRange constants
    {
        .stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
        .size = sizeof(PlayDrawConstants),
    };
    const VkPipelineLayoutCreateInfo layout
    {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
        .pushConstantRangeCount = 1,
        .pPushConstantRanges = &constants,
    };
    return vkCreatePipelineLayout(mContext.Device, &layout, nullptr, &inoutSurface.PipelineLayout) == VK_SUCCESS &&
           CreateTrianglePipeline(mContext.Device,
                                  inoutSurface.Pass,
                                  inoutSurface.PipelineLayout,
                                  inoutSurface.Extent,
                                  inoutSurface.Pipeline) == VK_SUCCESS;
}

bool VulkanFixture::createCommands(Surface& inoutSurface) const noexcept
{
    const VkCommandPoolCreateInfo pool
    {
        .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
        .queueFamilyIndex = mContext.QueueFamily,
    };
    if (vkCreateCommandPool(mContext.Device, &pool, nullptr, &inoutSurface.CommandPool) != VK_SUCCESS)
    {
        return false;
    }
    const VkCommandBufferAllocateInfo command
    {
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
        .commandPool = inoutSurface.CommandPool,
        .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
        .commandBufferCount = 1,
    };
    const VkFenceCreateInfo fence{ .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
    const VkSemaphoreCreateInfo semaphore{ .sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO };
    return vkAllocateCommandBuffers(mContext.Device, &command, &inoutSurface.Commands) == VK_SUCCESS &&
           vkCreateFence(mContext.Device, &fence, nullptr, &inoutSurface.AcquireFence) == VK_SUCCESS &&
           vkCreateFence(mContext.Device, &fence, nullptr, &inoutSurface.RenderFence) == VK_SUCCESS &&
           vkCreateFence(mContext.Device, &fence, nullptr, &inoutSurface.PresentFence) == VK_SUCCESS &&
           vkCreateSemaphore(mContext.Device, &semaphore, nullptr, &inoutSurface.Rendered) == VK_SUCCESS;
}

bool VulkanFixture::collectFlight(Surface& inoutSurface, uint64 timeout) noexcept
{
    if (inoutSurface.Pending == Flight::Idle || mHasDeviceLost == true)
    {
        return true;
    }
    VkFence fence = inoutSurface.AcquireFence;
    if (inoutSurface.Pending == Flight::Presenting)
    {
        fence = inoutSurface.PresentFence;
    }
    else if (inoutSurface.Pending == Flight::Rendering)
    {
        fence = inoutSurface.RenderFence;
    }
    const VkResult result = vkWaitForFences(mContext.Device, 1, &fence, VK_TRUE, timeout);
    if (observeResult(inoutSurface, result, "vkWaitForFences") == false)
    {
        return mHasDeviceLost;
    }
    // The present fence covers the render semaphore. Also wait for the
    // render submission's own fence before reusing its command buffer.
    if (inoutSurface.Pending == Flight::Presenting &&
        observeResult(inoutSurface, vkGetFenceStatus(mContext.Device, inoutSurface.RenderFence), "render completion") ==
            false)
    {
        return mHasDeviceLost;
    }
    // Each surface has one command buffer. Collect only after its render fence
    // and before reusing that buffer, including the final retiring submission.
    if (inoutSurface.Pending != Flight::Acquiring && inoutSurface.Timestamps != VK_NULL_HANDLE)
    {
        StaticArray<uint64, TIMESTAMP_COUNT> stamps{};
        if (vkGetQueryPoolResults(mContext.Device,
                                  inoutSurface.Timestamps,
                                  0,
                                  TIMESTAMP_COUNT,
                                  sizeof(uint64) * TIMESTAMP_COUNT,
                                  stamps.GetData(),
                                  sizeof(uint64),
                                  VK_QUERY_RESULT_64_BIT) == VK_SUCCESS)
        {
            const uint64 mask = ~uint64{0} >> (TIMESTAMP_WIDTH - mContext.TimestampBits);
            const uint64 ticks = (stamps[1] - stamps[0]) & mask;
            const uint64 elapsed = static_cast<uint64>(static_cast<foundation::float64>(ticks) *
                                                       static_cast<foundation::float64>(mContext.TimestampPeriod));
            mReport({"gpu",
                     inoutSurface.Generation,
                     inoutSurface.SwapchainGeneration,
                     "Vulkan",
                     inoutSurface.SubmittedFrame,
                     elapsed});
        }
    }
    inoutSurface.Pending = Flight::Idle;
    return true;
}

void VulkanFixture::submit(Surface& inoutSurface, const PlayFrame* frameOrNull) noexcept
{
    const uint64 recordStart = mIsMeasuring == true ? time::Now().Nanoseconds : 0;
    if (mIsMeasuring == true)
    {
        mAcquireWait += recordStart - mDrawStart;
        mDrawStart = 0;
    }
    const bool shouldDrawPlay =
        frameOrNull != nullptr && frameOrNull->DrawCount != 0 && inoutSurface.PipelineLayout != VK_NULL_HANDLE;
    if (shouldDrawPlay == true && inoutSurface.PlayPipeline == VK_NULL_HANDLE &&
        CreatePlayPipeline(mContext.Device,
                           inoutSurface.Pass,
                           inoutSurface.PipelineLayout,
                           inoutSurface.Extent,
                           inoutSurface.PlayPipeline) != VK_SUCCESS)
    {
        report(inoutSurface, "unsupported", "Play shader pipeline. Rebuild and reinstall the complete M3 APK.");
        inoutSurface.HasFailed = true;
        return;
    }
    const VkCommandBuffer command = inoutSurface.Commands;
    const VkCommandBufferBeginInfo begin
    {
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
        .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
    };
    if (observeResult(inoutSurface,
                      vkResetCommandPool(mContext.Device, inoutSurface.CommandPool, 0),
                      "vkResetCommandPool") == false ||
        observeResult(inoutSurface, vkBeginCommandBuffer(command, &begin), "vkBeginCommandBuffer") == false)
    {
        return;
    }
    const VkRenderPassBeginInfo pass
    {
        .sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,
        .renderPass = inoutSurface.Pass,
        .framebuffer = inoutSurface.Images[inoutSurface.AcquiredImage].Framebuffer,
        .renderArea = { .extent = inoutSurface.Extent },
        .clearValueCount = 1,
        .pClearValues = &CLEAR_COLOR,
    };
    const bool shouldDrawTriangle =
        shouldDrawPlay == false && inoutSurface.Pipeline != VK_NULL_HANDLE && inoutSurface.HasPresentedClear == true;
    if (inoutSurface.Timestamps != VK_NULL_HANDLE)
    {
        vkCmdResetQueryPool(command, inoutSurface.Timestamps, 0, TIMESTAMP_COUNT);
        vkCmdWriteTimestamp(command, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, inoutSurface.Timestamps, 0);
    }
    vkCmdBeginRenderPass(command, &pass, VK_SUBPASS_CONTENTS_INLINE);
    if (shouldDrawPlay == true)
    {
        vkCmdBindPipeline(command, VK_PIPELINE_BIND_POINT_GRAPHICS, inoutSurface.PlayPipeline);
        for (usize index = 0; index < frameOrNull->DrawCount; ++index)
        {
            const PlayDraw& draw = frameOrNull->Draws[index];
            vkCmdPushConstants(command,
                               inoutSurface.PipelineLayout,
                               VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
                               0,
                               sizeof(draw.Constants),
                               &draw.Constants);
            vkCmdDraw(command, draw.VertexCount, 1, 0, 0);
        }
    }
    else if (shouldDrawTriangle == true)
    {
        vkCmdBindPipeline(command, VK_PIPELINE_BIND_POINT_GRAPHICS, inoutSurface.Pipeline);
        vkCmdDraw(command, TRIANGLE_VERTICES, 1, 0, 0);
    }
    vkCmdEndRenderPass(command);
    if (inoutSurface.Timestamps != VK_NULL_HANDLE)
    {
        vkCmdWriteTimestamp(command, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, inoutSurface.Timestamps, 1);
    }
    const VkSubmitInfo submitInfo
    {
        .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
        .commandBufferCount = 1,
        .pCommandBuffers = &command,
        .signalSemaphoreCount = 1,
        .pSignalSemaphores = &inoutSurface.Rendered,
    };
    if (observeResult(inoutSurface, vkEndCommandBuffer(command), "vkEndCommandBuffer") == false ||
        observeResult(inoutSurface,
                      vkResetFences(mContext.Device, 1, &inoutSurface.RenderFence),
                      "reset render fence") == false ||
        observeResult(inoutSurface,
                      vkResetFences(mContext.Device, 1, &inoutSurface.PresentFence),
                      "reset present fence") == false)
    {
        return;
    }
    const uint64 submitStart = mIsMeasuring == true ? time::Now().Nanoseconds : 0;
    if (observeResult(inoutSurface,
                      vkQueueSubmit(mContext.Queue, 1, &submitInfo, inoutSurface.RenderFence),
                      "vkQueueSubmit") == false)
    {
        return;
    }
    inoutSurface.Pending = Flight::Rendering;
    if (mIsMeasuring == true)
    {
        const uint64 submitted = time::Now().Nanoseconds;
        inoutSurface.SubmittedFrame = ++mFrame;
        mReport({"cpu",
                 inoutSurface.Generation,
                 inoutSurface.SwapchainGeneration,
                 "Vulkan",
                 mFrame,
                 mPreparation,
                 submitStart - recordStart,
                 submitted - submitStart});
        mReport({"work",
                 inoutSurface.Generation,
                 inoutSurface.SwapchainGeneration,
                 "Vulkan",
                 mFrame,
                 mAcquireWait,
                 shouldDrawPlay == true ? frameOrNull->DrawCount : (shouldDrawTriangle == true ? 1 : 0),
                 submitted});
        mPreparation = 0;
        mAcquireWait = 0;
    }
    if (shouldDrawPlay == true && frameOrNull->Revision > mLastPlayRevision)
    {
        mLastPlayRevision = frameOrNull->Revision;
        report(inoutSurface, "play-submit", "Vulkan queue submission", mLastPlayRevision);
    }
    const VkSwapchainPresentFenceInfoEXT fence
    {
        .sType = VK_STRUCTURE_TYPE_SWAPCHAIN_PRESENT_FENCE_INFO_EXT,
        .swapchainCount = 1,
        .pFences = &inoutSurface.PresentFence,
    };
    const VkPresentInfoKHR present
    {
        .sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR,
        .pNext = &fence,
        .waitSemaphoreCount = 1,
        .pWaitSemaphores = &inoutSurface.Rendered,
        .swapchainCount = 1,
        .pSwapchains = &inoutSurface.Swapchain,
        .pImageIndices = &inoutSurface.AcquiredImage,
    };
    const VkResult result = vkQueuePresentKHR(mContext.Queue, &present);
    if (IsPresentEnqueued(result) == true)
    {
        inoutSurface.Pending = Flight::Presenting;
    }
    if (observeResult(inoutSurface, result, "vkQueuePresentKHR") == true)
    {
        if (inoutSurface.HasPresentedClear == false ||
            (shouldDrawTriangle == true && inoutSurface.HasPresentedTriangle == false))
        {
            report(inoutSurface,
                   "first-present",
                   shouldDrawPlay == true ? "play" : (shouldDrawTriangle == true ? "triangle" : "clear"));
        }
        inoutSurface.HasPresentedClear = true;
        inoutSurface.HasPresentedTriangle = inoutSurface.HasPresentedTriangle == true || shouldDrawTriangle == true;
    }
}

void VulkanFixture::drawSurface(Surface& inoutSurface, const PlayFrame* frameOrNull) noexcept
{
    const bool hasAcquiredImage = inoutSurface.Pending == Flight::Acquiring;
    if (collectFlight(inoutSurface) == false || mHasDeviceLost == true || inoutSurface.HasFailed == true)
    {
        return;
    }
    checkGeometry(inoutSurface);
    if (inoutSurface.HasFailed == true)
    {
        return;
    }
    if (inoutSurface.ShouldResize == true && inoutSurface.Swapchain != VK_NULL_HANDLE)
    {
        report(inoutSurface, "swapchain-retired", "resize-gpu-complete");
        releaseSwapchain(inoutSurface);
    }
    else if (hasAcquiredImage == true)
    {
        submit(inoutSurface, frameOrNull);
        return;
    }
    if (inoutSurface.Native == VK_NULL_HANDLE && bindWindow(inoutSurface) == false)
    {
        inoutSurface.HasFailed = true;
        return;
    }
    if (inoutSurface.Swapchain == VK_NULL_HANDLE && createSwapchain(inoutSurface) == false)
    {
        return;
    }
    if (observeResult(inoutSurface,
                      vkResetFences(mContext.Device, 1, &inoutSurface.AcquireFence),
                      "reset acquire fence") &&
        observeResult(inoutSurface,
                      vkAcquireNextImageKHR(mContext.Device,
                                            inoutSurface.Swapchain,
                                            0,
                                            VK_NULL_HANDLE,
                                            inoutSurface.AcquireFence,
                                            &inoutSurface.AcquiredImage),
                      "vkAcquireNextImageKHR"))
    {
        inoutSurface.Pending = Flight::Acquiring;
        if (collectFlight(inoutSurface) == true && mHasDeviceLost == false)
        {
            submit(inoutSurface, frameOrNull);
        }
    }
}

void VulkanFixture::Measure(const PlayFrame& frame, uint64 preparationNanoseconds, bool shouldRequestTwoImages) noexcept
{
    mIsMeasuring = true;
    mShouldRequestTwoImages = shouldRequestTwoImages;
    mPreparation += preparationNanoseconds;
    mDrawStart = time::Now().Nanoseconds;
    Draw(&frame);
    if (mDrawStart != 0)
    {
        mAcquireWait += time::Now().Nanoseconds - mDrawStart;
    }
    mIsMeasuring = false;
    mShouldRequestTwoImages = false;
}

void VulkanFixture::Draw(const PlayFrame* frameOrNull) noexcept
{
    const usize slot = mRetirement.GetActive();
    if (slot != SurfaceRetirement::NO_SLOT)
    {
        // Android can redeliver a window object. Wait for the old swapchain
        // before creating a second one for the same producer.
        for (usize retiring = 0; retiring < SurfaceRetirement::CAPACITY; ++retiring)
        {
            if (mRetirement.GetRetiringGeneration(retiring) != 0 &&
                mSurfaces[retiring].WindowOrNull == mSurfaces[slot].WindowOrNull)
            {
                return;
            }
        }
        Surface& surface = mSurfaces[slot];
        drawSurface(surface, frameOrNull);
        if (surface.HasFailed == true || mHasDeviceLost == true)
        {
            Detach(surface.Generation);
        }
    }
}

void VulkanFixture::releaseSwapchain(Surface& inoutSurface) const noexcept
{
    if (inoutSurface.Swapchain == VK_NULL_HANDLE)
    {
        return;
    }
    vkDestroyQueryPool(mContext.Device, inoutSurface.Timestamps, nullptr);
    vkDestroyCommandPool(mContext.Device, inoutSurface.CommandPool, nullptr);
    vkDestroyFence(mContext.Device, inoutSurface.AcquireFence, nullptr);
    vkDestroyFence(mContext.Device, inoutSurface.RenderFence, nullptr);
    vkDestroyFence(mContext.Device, inoutSurface.PresentFence, nullptr);
    vkDestroySemaphore(mContext.Device, inoutSurface.Rendered, nullptr);
    vkDestroyPipeline(mContext.Device, inoutSurface.PlayPipeline, nullptr);
    vkDestroyPipeline(mContext.Device, inoutSurface.Pipeline, nullptr);
    vkDestroyPipelineLayout(mContext.Device, inoutSurface.PipelineLayout, nullptr);
    for (Image& image : inoutSurface.Images)
    {
        vkDestroyFramebuffer(mContext.Device, image.Framebuffer, nullptr);
        vkDestroyImageView(mContext.Device, image.View, nullptr);
    }
    vkDestroyRenderPass(mContext.Device, inoutSurface.Pass, nullptr);
    vkDestroySwapchainKHR(mContext.Device, inoutSurface.Swapchain, nullptr);

    ANativeWindow* windowOrNull = inoutSurface.WindowOrNull;
    const VkSurfaceKHR native = inoutSurface.Native;
    const uint64 generation = inoutSurface.Generation;
    const uint64 host = inoutSurface.Host;
    const time::Timestamp checkGeometryUntil = inoutSurface.CheckGeometryUntil;
    const time::Timestamp lastGeometryCheck = inoutSurface.LastGeometryCheck;
    inoutSurface = {};
    inoutSurface.WindowOrNull = windowOrNull;
    inoutSurface.Native = native;
    inoutSurface.Generation = generation;
    inoutSurface.Host = host;
    inoutSurface.CheckGeometryUntil = checkGeometryUntil;
    inoutSurface.LastGeometryCheck = lastGeometryCheck;
}

void VulkanFixture::releaseSurface(Surface& inoutSurface) const noexcept
{
    const uint64 swapchain = inoutSurface.SwapchainGeneration;
    releaseSwapchain(inoutSurface);
    if (inoutSurface.Native != VK_NULL_HANDLE)
    {
        vkDestroySurfaceKHR(mContext.Instance, inoutSurface.Native, nullptr);
    }
    if (inoutSurface.WindowOrNull != nullptr)
    {
        ANativeWindow_release(inoutSurface.WindowOrNull);
    }
    mReport({"lease-released",
             inoutSurface.Generation,
             swapchain,
             mHasDeviceLost == true ? "device-lost" : "gpu-complete",
             0,
             0,
             0,
             0,
             0,
             inoutSurface.Host});
    inoutSurface = {};
}

bool VulkanFixture::CollectRetired() noexcept
{
    bool shouldPoll = false;
    const time::Timestamp now = time::Now();
    for (usize slot = 0; slot < SurfaceRetirement::CAPACITY; ++slot)
    {
        const uint64 generation = mRetirement.GetRetiringGeneration(slot);
        if (generation == 0)
        {
            continue;
        }
        Surface& surface = mSurfaces[slot];
        if (collectFlight(surface) == true)
        {
            releaseSurface(surface);
            (void)mRetirement.Complete(slot, generation);
        }
        else if (now.Nanoseconds - surface.RetiredAt.Nanoseconds < RETIREMENT_BUDGET.Nanoseconds)
        {
            shouldPoll = true;
        }
        else if (surface.HasPendingNotice == false)
        {
            report(surface, "retirement-timeout", "lease retained; close and reopen if graphics do not resume");
            surface.HasPendingNotice = true;
        }
    }
    return shouldPoll;
}

void VulkanFixture::Finish() noexcept
{
    // Drain the old attachment before ordinary shutdown. On timeout the
    // process-lifetime fixture keeps its resources and the lease. An Activity
    // replacement can continue polling them; process exit reclaims them.
    for (usize slot = 0; slot < SurfaceRetirement::CAPACITY; ++slot)
    {
        const uint64 generation = mRetirement.GetRetiringGeneration(slot);
        if (generation == 0)
        {
            continue;
        }
        Surface& surface = mSurfaces[slot];
        if (collectFlight(surface, RETIREMENT_BUDGET.Nanoseconds) == false)
        {
            report(surface, "retirement-timeout", "lease retained");
            return;
        }
        releaseSurface(surface);
        (void)mRetirement.Complete(slot, generation);
    }
    if (mContext.Device != VK_NULL_HANDLE)
    {
        vkDestroyDevice(mContext.Device, nullptr);
    }
    if (mContext.Instance != VK_NULL_HANDLE)
    {
        vkDestroyInstance(mContext.Instance, nullptr);
    }
    mContext = {};
    mHasDeviceLost = false;
}
} // namespace ludus::graphics::rhi::mobile
