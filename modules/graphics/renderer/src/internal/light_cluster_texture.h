#pragma once

#include <ludus/graphics/renderer/lighting.hpp>

namespace ludus::graphics::renderer::internal
{
/// Build the texture payload with optional exact masks for overflow cells. Older shaders still see the overflow tag.
[[nodiscard]] rhi::RasterStatus BuildLightClusterTexture(const LightClusterDescription& description,
                                                         const DirectLight* lightsOrNull,
                                                         foundation::usize count,
                                                         LightClusters& outClusters) noexcept;
} // namespace ludus::graphics::renderer::internal
