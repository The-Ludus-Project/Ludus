#pragma once

// Ordered-graph lowering of RenderGraphExecution::OrderedGraph and MergedOrderedGraph: a cooked chain of flat
// raster passes and bilinear upscales becomes one RHI ordered graph per frame. Every pass that loads the
// attachment its predecessor stored declares the union of that chain's read-only buffer uses, so the serial
// and merged compilations differ only in rhi::GraphCompileOptions::MergeRasterPasses. The renderer then joins
// the RHI raster groups back to cooked passes and logical resource versions.
// Thanks to Hans-Kristian Arntzen, "Render graphs and Vulkan — a deep dive", sections "Build physical render
// pass barriers" and "Render target aliasing" (2017),
// https://themaister.net/blog/2017/08/15/render-graphs-and-vulkan-a-deep-dive/, for deriving physical first
// loads, last stores and external consumers after grouping logical passes. Ludus groups only through the
// RHI's conservative R5 rule and reports why each boundary remains; see "Qualify pass merging (RG4b)" in
// docs/development/render-graph-pass-scheduling.md.

#include <ludus/foundation/base/types.h>

#include <ludus/content/render_graph_format/plan.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/graphics/renderer/render_graph.hpp>
#include <ludus/graphics/rhi/graph.h>

#include "render_graph_upscale.h"
#include "visibility_buffer.h"

namespace ludus::graphics::renderer::internal
{
/// Draws of one prepared flat view, as Renderer::DrawView records them (Renderer::describeOpaqueView).
struct OrderedViewDraws final
{
    foundation::Array<VisibilityDraw> Draws;
    rhi::BufferHandle Instances{};
    foundation::usize InstanceCount = 0;
    foundation::usize InstanceStride = 0;
    foundation::usize VertexStride = 0;
    rhi::RasterPipelineHandle Pipeline{};
    rhi::BindingSetHandle Bindings{};
    /// Clear depth of the view's convention.
    foundation::float32 ClearDepth = 1;
};
/// One cooked operation of the admitted ordered profile.
struct OrderedPass final
{
    /// Cooked serial operation index.
    foundation::uint32 Cooked = content::render_graph_format::ABSENT;
    /// Copied RHI pass name, 1..63 bytes; the caller's report storage keeps it alive.
    const char* Name = "";
    /// True for a bilinear upscale; false for a flat raster pass.
    bool IsUpscale = false;
    /// Logical index of the written allocation (a raster pass's shared color/depth backing, or the upscale
    /// destination) and its texture.
    foundation::uint32 Backing = content::render_graph_format::ABSENT;
    rhi::TextureHandle Texture{};
    /// Logical index of the sampled upscale source allocation, or ABSENT.
    foundation::uint32 SourceBacking = content::render_graph_format::ABSENT;
    /// Cooked attachment load/store; Color is filled in by the lowering.
    rhi::RasterPassDescription Attachment{};
    /// Raster draws; empty for an upscale.
    const OrderedViewDraws* ViewOrNull = nullptr;
    /// Upscale draw; ignored for a raster pass.
    RenderGraphUpscaleDraw Upscale{};
};
/// Inputs of one lowering. Passes are in cooked order; Resources/Textures index the cooked plan.
struct OrderedLoweringInputs final
{
    rhi::DeviceHandle Device{};
    foundation::BorrowedView<const OrderedPass> Passes;
    foundation::BorrowedView<const content::render_graph_format::Resource> Resources;
    foundation::BorrowedView<const content::render_graph_format::Pass> Plan;
    foundation::BorrowedView<const rhi::TextureHandle> Textures;
    bool ShouldMerge = false;
};
/// Explain retained raster groups using logical resource versions from the complete cooked plan.
void ExplainBoundaries(
    const OrderedLoweringInputs& inputs,
    const foundation::StaticArray<foundation::uint32, content::render_graph_format::MAX_PASSES>& groups,
    RenderGraphExecutionReport& inoutReport) noexcept;
/// Count what LowerOrderedGraph imports and declares, before any graph exists. Fills DrawCount and ResourceCount
/// of inoutReport and the busiest pass's declared uses in outUseCount; never touches the device beyond queries.
[[nodiscard]] rhi::RasterStatus MeasureOrderedGraph(const OrderedLoweringInputs& inputs,
                                                    RenderGraphExecutionReport& inoutReport,
                                                    foundation::uint32& outUseCount) noexcept;
/// Build and compile one ordered graph from inputs and fill the pass, resource, group and boundary fields of
/// inoutReport. On failure the graph is discarded, outGraph is preserved and inoutReport.FailedPass names the
/// cooked pass when one is to blame.
[[nodiscard]] rhi::RasterStatus LowerOrderedGraph(const OrderedLoweringInputs& inputs,
                                                  RenderGraphExecutionReport& inoutReport,
                                                  rhi::OrderedGraph& outGraph) noexcept;
} // namespace ludus::graphics::renderer::internal
