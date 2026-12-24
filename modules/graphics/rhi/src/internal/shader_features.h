#pragma once

#include <ludus/graphics/rhi/raster.h>
#include <ludus/graphics/rhi/render.h>
#include <ludus/graphics/rhi/rhi.h>

namespace ludus::graphics::rhi::internal
{
/// Check only the selected artifact before publishing any resource or scheduling driver work.
[[nodiscard]] RasterStatus CheckShaderFeatures(const ShaderDescription& shader, const StartupInfo& startup) noexcept;
void ReportShaderFloat64Unavailable() noexcept;
} // namespace ludus::graphics::rhi::internal
