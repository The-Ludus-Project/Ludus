#include "check.hpp"
#include "vulkan_device.hpp"
#include "vulkan_targets.hpp"

#include <ludus/foundation/base/types.h>

namespace ludus::graphics::rhi::mobile::qualification
{
namespace
{
// One cold-launch case, before the first swapchain is created. Resources
// are never shared with presentation or timed work.
struct Trial final
{
    explicit Trial(VkDevice device) noexcept : Device(device) {}
    Trial(const Trial&) = delete;
    Trial& operator=(const Trial&) = delete;
    ~Trial() noexcept
    {
        vkDestroyCommandPool(Device, Commands, nullptr);
        vkDestroyPipeline(Device, Pipeline, nullptr);
        vkDestroyPipelineLayout(Device, Layout, nullptr);
        vkDestroyShaderModule(Device, Compute, nullptr);
        vkDestroyDescriptorPool(Device, Descriptors, nullptr);
        vkDestroyDescriptorSetLayout(Device, Binding, nullptr);
        vkDestroyFramebuffer(Device, Target, nullptr);
        vkDestroyRenderPass(Device, Pass, nullptr);
        vkDestroyImageView(Device, View, nullptr);
        vkDestroyImage(Device, Image, nullptr);
        vkFreeMemory(Device, ImageMemory, nullptr);
        vkDestroyBuffer(Device, Buffer, nullptr);
        vkFreeMemory(Device, HostMemory, nullptr);
    }

    VkDevice Device;
    VkBuffer Buffer = VK_NULL_HANDLE;
    VkDeviceMemory HostMemory = VK_NULL_HANDLE;
    VkImage Image = VK_NULL_HANDLE;
    VkDeviceMemory ImageMemory = VK_NULL_HANDLE;
    VkImageView View = VK_NULL_HANDLE;
    VkRenderPass Pass = VK_NULL_HANDLE;
    VkFramebuffer Target = VK_NULL_HANDLE;
    VkDescriptorSetLayout Binding = VK_NULL_HANDLE;
    VkDescriptorPool Descriptors = VK_NULL_HANDLE;
    VkDescriptorSet Set = VK_NULL_HANDLE;
    VkPipelineLayout Layout = VK_NULL_HANDLE;
    VkPipeline Pipeline = VK_NULL_HANDLE;
    VkShaderModule Compute = VK_NULL_HANDLE;
    VkCommandPool Commands = VK_NULL_HANDLE;
};

bool Allocate(const VulkanDevice& context,
              const VkMemoryRequirements& requirements,
              VkMemoryPropertyFlags flags,
              VkDeviceMemory& outMemory) noexcept
{
    VkPhysicalDeviceMemoryProperties memory{};
    vkGetPhysicalDeviceMemoryProperties(context.Physical, &memory);
    for (uint32 index = 0; index < memory.memoryTypeCount; ++index)
    {
        if ((requirements.memoryTypeBits & (1U << index)) != 0 &&
            (memory.memoryTypes[index].propertyFlags & flags) == flags)
        {
            const VkMemoryAllocateInfo allocation
            {
                .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
                .allocationSize = requirements.size,
                .memoryTypeIndex = index,
            };
            return vkAllocateMemory(context.Device, &allocation, nullptr, &outMemory) == VK_SUCCESS;
        }
    }
    return false;
}

bool CreateBuffer(const VulkanDevice& context, bool isCompute, Trial& inoutTrial) noexcept
{
    const VkBufferCreateInfo buffer
    {
        .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
        .size = BYTES,
        .usage =
            VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
    };
    if (vkCreateBuffer(context.Device, &buffer, nullptr, &inoutTrial.Buffer) != VK_SUCCESS)
    {
        return false;
    }
    VkMemoryRequirements requirements{};
    vkGetBufferMemoryRequirements(context.Device, inoutTrial.Buffer, &requirements);
    constexpr VkMemoryPropertyFlags HOST = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    if (Allocate(context, requirements, HOST, inoutTrial.HostMemory) == false ||
        vkBindBufferMemory(context.Device, inoutTrial.Buffer, inoutTrial.HostMemory, 0) != VK_SUCCESS)
    {
        return false;
    }
    void* mappedOrNull = nullptr;
    if (vkMapMemory(context.Device, inoutTrial.HostMemory, 0, BYTES, 0, &mappedOrNull) != VK_SUCCESS)
    {
        return false;
    }
    for (usize index = 0; index < WORDS; ++index)
    {
        static_cast<uint32*>(mappedOrNull)[index] = 0;
    }
    if (isCompute == false)
    {
        for (usize index = 0; index < sizeof(MATERIAL) / sizeof(MATERIAL[0]); ++index)
        {
            static_cast<foundation::float32*>(mappedOrNull)[index] = MATERIAL[index];
        }
    }
    vkUnmapMemory(context.Device, inoutTrial.HostMemory);
    return true;
}

bool BindBuffer(bool isCompute, Trial& inoutTrial) noexcept
{
    const VkDevice device = inoutTrial.Device;
    const VkDescriptorType type =
        isCompute == true ? VK_DESCRIPTOR_TYPE_STORAGE_BUFFER : VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    const VkDescriptorSetLayoutBinding binding
    {
        .descriptorType = type,
        .descriptorCount = 1,
        .stageFlags = isCompute == true ? VK_SHADER_STAGE_COMPUTE_BIT : VK_SHADER_STAGE_FRAGMENT_BIT,
    };
    const VkDescriptorSetLayoutCreateInfo layout
    {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .bindingCount = 1,
        .pBindings = &binding,
    };
    const VkDescriptorPoolSize size{type, 1};
    const VkDescriptorPoolCreateInfo pool
    {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
        .maxSets = 1,
        .poolSizeCount = 1,
        .pPoolSizes = &size,
    };
    if (vkCreateDescriptorSetLayout(device, &layout, nullptr, &inoutTrial.Binding) != VK_SUCCESS ||
        vkCreateDescriptorPool(device, &pool, nullptr, &inoutTrial.Descriptors) != VK_SUCCESS)
    {
        return false;
    }
    const VkDescriptorSetAllocateInfo request
    {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
        .descriptorPool = inoutTrial.Descriptors,
        .descriptorSetCount = 1,
        .pSetLayouts = &inoutTrial.Binding,
    };
    if (vkAllocateDescriptorSets(device, &request, &inoutTrial.Set) != VK_SUCCESS)
    {
        return false;
    }
    const VkDescriptorBufferInfo buffer{inoutTrial.Buffer, 0, BYTES};
    const VkWriteDescriptorSet write
    {
        .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
        .dstSet = inoutTrial.Set,
        .descriptorCount = 1,
        .descriptorType = type,
        .pBufferInfo = &buffer,
    };
    vkUpdateDescriptorSets(device, 1, &write, 0, nullptr);
    const VkPipelineLayoutCreateInfo pipeline
    {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
        .setLayoutCount = 1,
        .pSetLayouts = &inoutTrial.Binding,
    };
    return vkCreatePipelineLayout(device, &pipeline, nullptr, &inoutTrial.Layout) == VK_SUCCESS;
}

bool CreateTarget(const VulkanDevice& context, Trial& inoutTrial) noexcept
{
    constexpr VkFormat FORMAT = VK_FORMAT_R8G8B8A8_UNORM;
    const VkImageCreateInfo image
    {
        .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
        .imageType = VK_IMAGE_TYPE_2D,
        .format = FORMAT,
        .extent = {SIDE, SIDE, 1},
        .mipLevels = 1,
        .arrayLayers = 1,
        .samples = VK_SAMPLE_COUNT_1_BIT,
        .usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
    };
    const VkDevice device = context.Device;
    if (vkCreateImage(device, &image, nullptr, &inoutTrial.Image) != VK_SUCCESS)
    {
        return false;
    }
    VkMemoryRequirements requirements{};
    vkGetImageMemoryRequirements(device, inoutTrial.Image, &requirements);
    if (Allocate(context, requirements, 0, inoutTrial.ImageMemory) == false ||
        vkBindImageMemory(device, inoutTrial.Image, inoutTrial.ImageMemory, 0) != VK_SUCCESS)
    {
        return false;
    }
    const VkImageViewCreateInfo view
    {
        .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
        .image = inoutTrial.Image,
        .viewType = VK_IMAGE_VIEW_TYPE_2D,
        .format = FORMAT,
        .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1},
    };
    const VkAttachmentDescription attachment
    {
        .format = FORMAT,
        .samples = VK_SAMPLE_COUNT_1_BIT,
        .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
        .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
        .stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE,
        .stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
        .finalLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
    };
    const VkAttachmentReference color{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    const VkSubpassDescription subpass
    {
        .pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS,
        .colorAttachmentCount = 1,
        .pColorAttachments = &color,
    };
    // The copy writes over the material buffer only after fragment reads
    // finish and the final color attachment transition is visible.
    const VkSubpassDependency dependency
    {
        .srcSubpass = 0,
        .dstSubpass = VK_SUBPASS_EXTERNAL,
        .srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
        .dstStageMask = VK_PIPELINE_STAGE_TRANSFER_BIT,
        .srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_UNIFORM_READ_BIT,
        .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT,
    };
    const VkRenderPassCreateInfo pass
    {
        .sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO,
        .attachmentCount = 1,
        .pAttachments = &attachment,
        .subpassCount = 1,
        .pSubpasses = &subpass,
        .dependencyCount = 1,
        .pDependencies = &dependency,
    };
    if (vkCreateImageView(device, &view, nullptr, &inoutTrial.View) != VK_SUCCESS ||
        vkCreateRenderPass(device, &pass, nullptr, &inoutTrial.Pass) != VK_SUCCESS)
    {
        return false;
    }
    const VkFramebufferCreateInfo target
    {
        .sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO,
        .renderPass = inoutTrial.Pass,
        .attachmentCount = 1,
        .pAttachments = &inoutTrial.View,
        .width = SIDE,
        .height = SIDE,
        .layers = 1,
    };
    return vkCreateFramebuffer(device, &target, nullptr, &inoutTrial.Target) == VK_SUCCESS;
}

bool CreateCompute(Trial& inoutTrial) noexcept
{
    const VkShaderModuleCreateInfo module
    {
        .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
        .codeSize = sizeof(INTEGER),
        .pCode = INTEGER,
    };
    if (vkCreateShaderModule(inoutTrial.Device, &module, nullptr, &inoutTrial.Compute) != VK_SUCCESS)
    {
        return false;
    }
    const VkPipelineShaderStageCreateInfo stage
    {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
        .stage = VK_SHADER_STAGE_COMPUTE_BIT,
        .module = inoutTrial.Compute,
        .pName = "main",
    };
    const VkComputePipelineCreateInfo pipeline
    {
        .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
        .stage = stage,
        .layout = inoutTrial.Layout,
    };
    return vkCreateComputePipelines(inoutTrial.Device, VK_NULL_HANDLE, 1, &pipeline, nullptr, &inoutTrial.Pipeline) ==
           VK_SUCCESS;
}

void Record(VkCommandBuffer command, const Trial& trial, bool isCompute) noexcept
{
    const VkPipelineBindPoint point =
        isCompute == true ? VK_PIPELINE_BIND_POINT_COMPUTE : VK_PIPELINE_BIND_POINT_GRAPHICS;
    vkCmdBindPipeline(command, point, trial.Pipeline);
    vkCmdBindDescriptorSets(command, point, trial.Layout, 0, 1, &trial.Set, 0, nullptr);
    if (isCompute == true)
    {
        vkCmdDispatch(command, WORDS, 1, 1);
    }
    else
    {
        const VkClearValue clear{};
        const VkRenderPassBeginInfo pass
        {
            .sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,
            .renderPass = trial.Pass,
            .framebuffer = trial.Target,
            .renderArea = {{0, 0}, {SIDE, SIDE}},
            .clearValueCount = 1,
            .pClearValues = &clear,
        };
        vkCmdBeginRenderPass(command, &pass, VK_SUBPASS_CONTENTS_INLINE);
        constexpr uint32 TRIANGLE_VERTICES = 3;
        vkCmdDraw(command, TRIANGLE_VERTICES, 1, 0, 0);
        vkCmdEndRenderPass(command);
        const VkBufferImageCopy copy
        {
            .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
            .imageExtent = {SIDE, SIDE, 1},
        };
        vkCmdCopyImageToBuffer(command, trial.Image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, trial.Buffer, 1, &copy);
    }
    const VkMemoryBarrier barrier
    {
        .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
        .srcAccessMask = isCompute == true ? VK_ACCESS_SHADER_WRITE_BIT : VK_ACCESS_TRANSFER_WRITE_BIT,
        .dstAccessMask = VK_ACCESS_HOST_READ_BIT,
    };
    vkCmdPipelineBarrier(command,
                         isCompute == true ? VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT : VK_PIPELINE_STAGE_TRANSFER_BIT,
                         VK_PIPELINE_STAGE_HOST_BIT,
                         0,
                         1,
                         &barrier,
                         0,
                         nullptr,
                         0,
                         nullptr);
}

VkResult Execute(const VulkanDevice& context, Trial& inoutTrial, bool isCompute, Result& outResult) noexcept
{
    const VkCommandPoolCreateInfo pool
    {
        .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
        .queueFamilyIndex = context.QueueFamily,
    };
    VkResult status = vkCreateCommandPool(context.Device, &pool, nullptr, &inoutTrial.Commands);
    if (status != VK_SUCCESS)
    {
        return status;
    }
    const VkCommandBufferAllocateInfo allocation
    {
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
        .commandPool = inoutTrial.Commands,
        .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
        .commandBufferCount = 1,
    };
    VkCommandBuffer command = VK_NULL_HANDLE;
    status = vkAllocateCommandBuffers(context.Device, &allocation, &command);
    if (status != VK_SUCCESS)
    {
        return status;
    }
    const VkCommandBufferBeginInfo begin
    {
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
        .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
    };
    status = vkBeginCommandBuffer(command, &begin);
    if (status != VK_SUCCESS)
    {
        return status;
    }
    Record(command, inoutTrial, isCompute);
    status = vkEndCommandBuffer(command);
    if (status != VK_SUCCESS)
    {
        return status;
    }
    const VkSubmitInfo submit
    {
        .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
        .commandBufferCount = 1,
        .pCommandBuffers = &command,
    };
    status = vkQueueSubmit(context.Queue, 1, &submit, VK_NULL_HANDLE);
    if (status != VK_SUCCESS)
    {
        return status;
    }
    // This opt-in startup queue has no pending surface or presentation work.
    status = vkQueueWaitIdle(context.Queue);
    if (status != VK_SUCCESS)
    {
        return status;
    }
    void* mappedOrNull = nullptr;
    status = vkMapMemory(context.Device, inoutTrial.HostMemory, 0, BYTES, 0, &mappedOrNull);
    if (status == VK_SUCCESS)
    {
        for (usize index = 0; index < WORDS; ++index)
        {
            outResult[index] = static_cast<const uint32*>(mappedOrNull)[index];
        }
        vkUnmapMemory(context.Device, inoutTrial.HostMemory);
    }
    return status;
}

bool CheckCase(const VulkanDevice& context,
               ReportGraphics report,
               const char* label,
               const uint32* fragmentOrNull,
               usize bytes) noexcept
{
    report({"driver-case", 0, 0, label});
    const bool isCompute = fragmentOrNull == nullptr;
    Trial trial(context.Device);
    if (CreateBuffer(context, isCompute, trial) == false || BindBuffer(isCompute, trial) == false)
    {
        report({"driver-setup-error", 0, 0, label});
        return false;
    }
    const bool isReady =
        isCompute == true ? CreateCompute(trial)
                          : CreateTarget(context, trial) == true && CreateFixturePipeline(context.Device,
                                                                                          trial.Pass,
                                                                                          trial.Layout,
                                                                                          {SIDE, SIDE},
                                                                                          VERTEX,
                                                                                          sizeof(VERTEX),
                                                                                          fragmentOrNull,
                                                                                          bytes,
                                                                                          trial.Pipeline) == VK_SUCCESS;
    if (isReady == false)
    {
        report({"driver-pipeline-error", 0, 0, label});
        return false;
    }
    Result actual{};
    const VkResult status = Execute(context, trial, isCompute, actual);
    if (status != VK_SUCCESS)
    {
        report({"driver-execution-error", 0, 0, label, 0, 0, 0, 0, static_cast<foundation::int32>(status)});
        return false;
    }
    Compare(report, label, actual, isCompute == true ? INTEGERS : REFERENCE);
    return true;
}
} // namespace

bool CheckVulkanDriver(const VulkanDevice& context, ReportGraphics report) noexcept
{
    return CheckCase(context, report, "original", ORIGINAL, sizeof(ORIGINAL)) == true &&
           CheckCase(context, report, "variant", VARIANT, sizeof(VARIANT)) == true &&
           CheckCase(context, report, "integer", nullptr, 0) == true;
}
} // namespace ludus::graphics::rhi::mobile::qualification
