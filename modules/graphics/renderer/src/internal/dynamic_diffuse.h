#pragma once

#include <ludus/graphics/renderer/render_graph.hpp>
#include <ludus/graphics/rhi/graph.h>
#include <ludus/graphics/rhi/ray.h>

namespace ludus::graphics::renderer::internal
{
/// One candidate's immutable world-space field. Only the committed scene may encode it.
class DynamicDiffuse final
{
public:
    DynamicDiffuse() noexcept = default;
    ~DynamicDiffuse() noexcept;
    DynamicDiffuse(const DynamicDiffuse&) = delete;
    DynamicDiffuse& operator=(const DynamicDiffuse&) = delete;
    [[nodiscard]] rhi::RasterStatus Prepare(rhi::DeviceHandle device,
                                            const RenderGraphSceneDescription& scene) noexcept;
    [[nodiscard]] rhi::RasterStatus Poll() noexcept;
    [[nodiscard]] rhi::RasterStatus Encode(rhi::SurfaceHandle surface) noexcept;
    [[nodiscard]] rhi::RasterBindingResource GetField() const noexcept;

private:
    [[nodiscard]] rhi::RasterStatus compile() noexcept;
    rhi::DeviceHandle mDevice{};
    rhi::RayGeometryHandle mGeometry{};
    rhi::RaySceneHandle mScene{};
    rhi::BufferHandle mInputs{};
    rhi::BufferHandle mField{};
    rhi::RasterShaderHandle mShader{};
    rhi::BindingLayoutHandle mLayout{};
    rhi::BindingSetHandle mBindings{};
    rhi::ComputePipelineHandle mPipeline{};
    rhi::OrderedGraph mGraph{};
    foundation::usize mInputBytes = 0;
    bool mIsActive = false;
    bool mHasScene = false;
    bool mHasPipeline = false;
    bool mIsCompiled = false;
    bool mHasEncoded = false;
};
} // namespace ludus::graphics::renderer::internal
