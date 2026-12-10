#include "vulkan_targets.hpp"

#include <ludus/foundation/base/types.h>

namespace ludus::graphics::rhi::mobile
{
namespace
{
using foundation::uint32;
using foundation::usize;

// Generated from the fixture's GLSL by the pinned Android NDK's glslc.
constexpr uint32 VERTEX_CODE[] =
#include "fixture.vert.inc"
    ;
constexpr uint32 FRAGMENT_CODE[] =
#include "fixture.frag.inc"
    ;

constexpr uint32 PLAY_VERTEX_CODE[] =
#include "play.vert.inc"
    ;
constexpr uint32 PLAY_FRAGMENT_CODE[] =
#include "play.frag.inc"
    ;

VkResult CreateShader(VkDevice device, const uint32* code, usize bytes, VkShaderModule& outModule) noexcept
{
    const VkShaderModuleCreateInfo info
    {
        .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
        .codeSize = bytes,
        .pCode = code,
    };
    return vkCreateShaderModule(device, &info, nullptr, &outModule);
}

VkResult CreatePipeline(VkDevice device,
                        VkRenderPass pass,
                        VkPipelineLayout layout,
                        VkExtent2D extent,
                        VkShaderModule vertex,
                        VkShaderModule fragment,
                        VkPipeline& outPipeline) noexcept
{
    const VkPipelineShaderStageCreateInfo stages[] = {
        {
            .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
            .stage = VK_SHADER_STAGE_VERTEX_BIT,
            .module = vertex,
            .pName = "main",
        },
        {
            .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
            .stage = VK_SHADER_STAGE_FRAGMENT_BIT,
            .module = fragment,
            .pName = "main",
        },
    };
    constexpr uint32 STAGE_COUNT = sizeof(stages) / sizeof(stages[0]);
    const VkPipelineVertexInputStateCreateInfo vertexInput
    {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO,
    };
    const VkPipelineInputAssemblyStateCreateInfo inputAssembly
    {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
        .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,
    };
    const VkViewport viewport
    {
        .width = static_cast<foundation::float32>(extent.width),
        .height = static_cast<foundation::float32>(extent.height),
        .maxDepth = 1.0F,
    };
    const VkRect2D scissor{ .extent = extent };
    const VkPipelineViewportStateCreateInfo viewportState
    {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
        .viewportCount = 1,
        .pViewports = &viewport,
        .scissorCount = 1,
        .pScissors = &scissor,
    };
    const VkPipelineRasterizationStateCreateInfo rasterization
    {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
        .polygonMode = VK_POLYGON_MODE_FILL,
        .lineWidth = 1.0F,
    };
    const VkPipelineMultisampleStateCreateInfo multisample
    {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
        .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT,
    };
    const VkPipelineColorBlendAttachmentState attachment
    {
        .colorWriteMask =
            VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT,
    };
    const VkPipelineColorBlendStateCreateInfo blend
    {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
        .attachmentCount = 1,
        .pAttachments = &attachment,
    };
    const VkGraphicsPipelineCreateInfo info
    {
        .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
        .stageCount = STAGE_COUNT,
        .pStages = stages,
        .pVertexInputState = &vertexInput,
        .pInputAssemblyState = &inputAssembly,
        .pViewportState = &viewportState,
        .pRasterizationState = &rasterization,
        .pMultisampleState = &multisample,
        .pColorBlendState = &blend,
        .layout = layout,
        .renderPass = pass,
    };
    return vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, 1, &info, nullptr, &outPipeline);
}

VkResult CreateFixturePipeline(VkDevice device,
                               VkRenderPass pass,
                               VkPipelineLayout layout,
                               VkExtent2D extent,
                               const uint32* vertexCode,
                               usize vertexBytes,
                               const uint32* fragmentCode,
                               usize fragmentBytes,
                               VkPipeline& outPipeline) noexcept
{
    VkShaderModule vertex = VK_NULL_HANDLE;
    VkShaderModule fragment = VK_NULL_HANDLE;
    VkResult result = CreateShader(device, vertexCode, vertexBytes, vertex);
    if (result == VK_SUCCESS)
    {
        result = CreateShader(device, fragmentCode, fragmentBytes, fragment);
    }
    if (result == VK_SUCCESS)
    {
        result = CreatePipeline(device, pass, layout, extent, vertex, fragment, outPipeline);
    }
    vkDestroyShaderModule(device, fragment, nullptr);
    vkDestroyShaderModule(device, vertex, nullptr);
    return result;
}
} // namespace

VkResult CreateTrianglePipeline(VkDevice device,
                                VkRenderPass pass,
                                VkPipelineLayout layout,
                                VkExtent2D extent,
                                VkPipeline& outPipeline) noexcept
{
    return CreateFixturePipeline(device,
                                 pass,
                                 layout,
                                 extent,
                                 VERTEX_CODE,
                                 sizeof(VERTEX_CODE),
                                 FRAGMENT_CODE,
                                 sizeof(FRAGMENT_CODE),
                                 outPipeline);
}

VkResult CreatePlayPipeline(VkDevice device,
                            VkRenderPass pass,
                            VkPipelineLayout layout,
                            VkExtent2D extent,
                            VkPipeline& outPipeline) noexcept
{
    return CreateFixturePipeline(device,
                                 pass,
                                 layout,
                                 extent,
                                 PLAY_VERTEX_CODE,
                                 sizeof(PLAY_VERTEX_CODE),
                                 PLAY_FRAGMENT_CODE,
                                 sizeof(PLAY_FRAGMENT_CODE),
                                 outPipeline);
}
} // namespace ludus::graphics::rhi::mobile
