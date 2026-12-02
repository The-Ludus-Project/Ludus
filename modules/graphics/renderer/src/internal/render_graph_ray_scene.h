#pragma once

#include "reference_data.h"
#include <ludus/graphics/renderer/render_graph.hpp>

#include <ludus/foundation/containers/borrowed_view.hpp>

namespace ludus::graphics::renderer::internal
{
/// Borrowed immutable mesh plus the graph's explicit flat material and World transform.
struct GraphRaySceneInput final
{
    const ReferenceMeshData* MeshOrNull = nullptr;
    math::Affine3 MeshToWorld{};
    math::Vector3 Color{};
    uint64 SourceId = 0;
};
/// Freeze only the triangle ray profile's inputs. No lighting or CPU transport.
/// Consumes borrowed inputs before return, copies every surface, and builds the
/// shared BVH against a bounded setup budget. Failure preserves a null job.
[[nodiscard]] rhi::RasterStatus BuildGraphRayScene(foundation::BorrowedView<const GraphRaySceneInput> inputs,
                                                   const ReferenceCaptureDescription& description,
                                                   usize byteBudget,
                                                   core::UniquePtr<ReferenceJob>& outJob) noexcept;
/// Copy material-bound graph geometry, maps, lights and World-feature tables into an owned job, validating
/// every input against the bounded peak budget. Consumes the borrowed description before return; the job has no
/// BVH, emitter selection, environment distribution or prepared camera until FinishMaterialGraphRayScene.
/// Writes the description's diagnostics on the caller's thread. Failure preserves a null output.
[[nodiscard]] rhi::RasterStatus FreezeMaterialGraphRayScene(const RenderGraphSceneDescription& source,
                                                            const ReferenceCaptureDescription& description,
                                                            usize byteBudget,
                                                            core::UniquePtr<ReferenceJob>& outJob) noexcept;
/// Build the BVH, emitter selection, environment distribution and camera of a frozen job. Reads and writes only
/// the job, so it may run on any one thread while no other thread touches the job. A requested stopOrNull ends the
/// build early with InvalidState. Failure leaves the job partially built; discard it.
[[nodiscard]] rhi::RasterStatus FinishMaterialGraphRayScene(ReferenceJob& inoutJob,
                                                            const ReferenceBuildStop* stopOrNull = nullptr) noexcept;
/// Triangles the graph scene's included items reference, before validation; an estimate of its preparation cost.
[[nodiscard]] usize CountMaterialGraphRayTriangles(const RenderGraphSceneDescription& source) noexcept;
/// Freeze and finish material-bound graph geometry, maps and lights on the caller's thread, preserving output on
/// failure.
[[nodiscard]] rhi::RasterStatus BuildMaterialGraphRayScene(const RenderGraphSceneDescription& source,
                                                           const ReferenceCaptureDescription& description,
                                                           usize byteBudget,
                                                           core::UniquePtr<ReferenceJob>& outJob) noexcept;
} // namespace ludus::graphics::renderer::internal
