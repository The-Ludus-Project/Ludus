#pragma once

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/graphics/renderer/cpu_graph.hpp>

namespace ludus::graphics::renderer::internal
{
/// Frozen RendererStatic mesh and instance streams shared by all raster operations in a configuration.
struct CpuGeometry final
{
    static constexpr foundation::usize STREAM_COUNT = 2;
    using Streams = foundation::StaticArray<render_graph_cpu::CpuVertexStream, STREAM_COUNT>;
    foundation::Array<Streams> Items;

    [[nodiscard]] render_graph_cpu::CpuGraphStatus Prepare(render_graph_cpu::CpuResourceStore& inoutStore,
                                                           const RenderGraphSceneDescription& scene,
                                                           const ViewDescription& camera,
                                                           foundation::usize budget) noexcept;
    [[nodiscard]] render_graph_cpu::CpuGraphStatus
    MakeDraws(const RenderGraphSceneDescription& scene,
              const CpuGraphOperation& operation,
              foundation::Array<render_graph_cpu::CpuRasterDraw>& outDraws) const noexcept;
};
} // namespace ludus::graphics::renderer::internal
