#pragma once

#include <ludus/foundation/base/types.h>

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/graphics/rhi/raster.h>

namespace ludus::graphics::renderer::internal
{
/// Owns the optional SDR program and the pipeline for each destination used by a renderer.
class SdrCompositor final
{
public:
    [[nodiscard]] rhi::RasterStatus Prepare(rhi::DeviceHandle device, rhi::RasterTarget target) noexcept;
    [[nodiscard]] rhi::RasterPipelineHandle GetPipeline(rhi::RasterTarget target) const noexcept;
    [[nodiscard]] rhi::RasterStatus Bind(rhi::DeviceHandle device,
                                         rhi::TextureViewHandle texture,
                                         rhi::SamplerHandle sampler,
                                         rhi::BufferHandle parameters,
                                         rhi::BindingSetHandle& outBindings) const noexcept;
    void Reset(rhi::DeviceHandle device) noexcept;

private:
    struct Pipeline final
    {
        rhi::RasterPipelineHandle Handle{};
        rhi::RasterStatus Status = rhi::RasterStatus::NotReady;
    };
    static constexpr foundation::usize TARGET_COUNT = 3;
    [[nodiscard]] static foundation::usize getTargetIndex(rhi::RasterTarget target) noexcept;
    [[nodiscard]] rhi::RasterStatus prepareProgram(rhi::DeviceHandle device) noexcept;

    rhi::RasterStatus mProgram = rhi::RasterStatus::NotReady;
    rhi::RasterShaderHandle mVertex{};
    rhi::RasterShaderHandle mFragment{};
    rhi::BindingLayoutHandle mLayout{};
    foundation::StaticArray<Pipeline, TARGET_COUNT> mPipelines{};
};
} // namespace ludus::graphics::renderer::internal
