#pragma once

#include <ludus/graphics/rhi/raster.h>

namespace ludus::tests::mip_streaming
{
/// Run the representative Stage 6 mip-chain and mesh-chunk workload trace on a dedicated RHI device.
/// @param vertexCode Compiled vertex shader from the shared mip_streaming shader recipe.
/// @param fragmentCode Compiled fragment shader from the shared mip_streaming shader recipe.
/// @pre No device created by the preceding fixture remains live on this process.
/// @return True when every transfer, pixel oracle check, owner-thread timing sample and cleanup succeeds.
[[nodiscard]] bool
RunRepresentativeWorkload(const ludus::graphics::rhi::RasterShaderDescription& vertexCode,
                          const ludus::graphics::rhi::RasterShaderDescription& fragmentCode) noexcept;
} // namespace ludus::tests::mip_streaming
