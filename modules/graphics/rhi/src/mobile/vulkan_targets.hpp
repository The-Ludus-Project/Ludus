#pragma once

#include <vulkan/vulkan.h>

namespace ludus::graphics::rhi::mobile
{
[[nodiscard]] VkResult CreatePlayPipeline(VkDevice device,
                                          VkRenderPass pass,
                                          VkPipelineLayout layout,
                                          VkExtent2D extent,
                                          VkPipeline& outPipeline) noexcept;

[[nodiscard]] VkResult CreateTrianglePipeline(VkDevice device,
                                              VkRenderPass pass,
                                              VkPipelineLayout layout,
                                              VkExtent2D extent,
                                              VkPipeline& outPipeline) noexcept;
} // namespace ludus::graphics::rhi::mobile
