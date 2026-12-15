#pragma once

#include "fixture.hpp"

#include <vulkan/vulkan.h>

namespace ludus::graphics::rhi::mobile
{
[[nodiscard]] VkResult CreateFixturePipeline(VkDevice device,
                                             VkRenderPass pass,
                                             VkPipelineLayout layout,
                                             VkExtent2D extent,
                                             const uint32* vertexCode,
                                             usize vertexBytes,
                                             const uint32* fragmentCode,
                                             usize fragmentBytes,
                                             VkPipeline& outPipeline) noexcept;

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
