#pragma once

#include <ludus/foundation/base/compiler.h>
#include <ludus/graphics/renderer/renderer.hpp>

namespace ludus::graphics::renderer
{
class RenderGraph;
}

namespace ludus::graphics::renderer::internal
{
/// Extent and accumulation of one graph ray launch, for the GPU job and the CPU dispatch alike.
struct GraphRayLaunch final
{
    foundation::uint32 Width = 0;               ///< Image pixels per row; one for work items.
    foundation::uint32 Height = 0;              ///< Image rows; one for work items.
    foundation::uint32 WorkItemCount = 0;       ///< Buffer-only launch items; zero for an image launch.
    foundation::uint32 AccumulationSamples = 0; ///< Sample limit; zero accumulates without an authored limit.
};
/// Describe the view of a graph ray launch to the shared scene packing. The caller sets Seed.
/// @return Whether the camera has a supported (conventional, finite) depth range; outDescription is unchanged if not.
[[nodiscard]] bool TryMakeGraphRayCapture(const ViewDescription& camera,
                                          const GraphRayLaunch& launch,
                                          ReferenceCaptureDescription& outDescription) noexcept;
/// One immutable ray invocation's scene inputs and owned GPU job.
/// The borrowed renderer context outlives this owner. All calls use the RHI owner
/// thread between frames. Sequence command ownership belongs to the graph Scene.
class RenderGraphRayPass final
{
public:
    RenderGraphRayPass() noexcept = default;
    ~RenderGraphRayPass() noexcept;
    RenderGraphRayPass(const RenderGraphRayPass&) = delete;
    RenderGraphRayPass& operator=(const RenderGraphRayPass&) = delete;
    [[nodiscard]] rhi::RasterStatus Initialize(Renderer& inoutContext,
                                               Snapshot snapshot,
                                               const ViewDescription& camera,
                                               foundation::uint32 width,
                                               foundation::uint32 height,
                                               const RenderGraphSceneDescription* sceneOrNull = nullptr,
                                               const GpuPreviewGraphInvocation* invocationOrNull = nullptr) noexcept;
    [[nodiscard]] LUDUS_INLINE GpuPreview GetJob() const noexcept
    {
        return mJob;
    }
    // Borrowed accumulation handle of a completed preview job; backs RenderGraph::GetAccumulation for frame
    // captures. Keep the completed preview/frame alive through the readback.
    [[nodiscard]] static rhi::RasterStatus
    GetAccumulation(Renderer& inoutRenderer, GpuPreview preview, rhi::BufferHandle& outBuffer) noexcept;
    // Only the opacity fixture opts a fresh native preview into layout B, before reserving any scenes.
    [[nodiscard]] static rhi::RasterStatus EnableOpacityPartitioningForTesting(Renderer& inoutRenderer) noexcept;
    // Check the actual traversal flag on a live preview before writing its benchmark receipt.
    [[nodiscard]] static bool HasMixedOpacityRangesForTesting(const Renderer& renderer, GpuPreview preview) noexcept;
    // Test-only alias of GetAccumulation for fixtures that drive a Renderer preview directly.
    [[nodiscard]] static rhi::RasterStatus
    GetAccumulationForTesting(Renderer& inoutRenderer, GpuPreview preview, rhi::BufferHandle& outBuffer) noexcept;
    // Borrow a completed graph pass's raw history for parity checks. The graph and
    // completed frame remain alive; no production readback or installed API is added.
    // Set the CPU ceiling the ray contexts of graphs initialized next are created with; zero restores
    // RENDER_GRAPH_RAY_CPU_BYTES. Not thread-safe: a test sets it, initializes its graph, then restores it.
    static void SetNextGraphRayCpuBytesForTesting(foundation::usize bytes) noexcept;
    // Prepare graph ray scenes of at least workerTriangles frozen triangles on the renderer's worker lane, and hold
    // every worker preparation before its stages while isHeld is set. Zero triangles restores
    // GPU_PREVIEW_WORKER_SCENE_TRIANGLES. Process-wide; a released or destroyed job cancels its held preparation.
    static void SetScenePreparationForTesting(foundation::usize workerTriangles, bool isHeld) noexcept;
    // GPU preview ray scenes packed in this process so far (PackGpuScene runs of BeginGpuPreview preparations), so a
    // test can tell a pass that reused a shared packed scene from one that packed it again. Process-wide.
    [[nodiscard]] static foundation::uint64 GetScenePacksForTesting() noexcept;
    // Updates of the graph that built a ray scene, so a test can tell a rebuild from an immediate refusal.
    [[nodiscard]] static foundation::uint64 GetGraphRaySceneBuildsForTesting(const RenderGraph& graph) noexcept;
    [[nodiscard]] static rhi::RasterStatus GetGraphAccumulationForTesting(RenderGraph& inoutGraph,
                                                                          foundation::uint32 pass,
                                                                          rhi::BufferHandle& outBuffer) noexcept;
    [[nodiscard]] rhi::RasterStatus Poll() noexcept;
    // Prepare one band of a tiled capture from the committed camera; the whole image releases the band. Ready once
    // it is bound, Pending while its uniform or bindings are created. A pass that reads a visibility buffer needs its
    // producer here: the band copies bindings that read the producer's image.
    [[nodiscard]] rhi::RasterStatus PrepareTile(const GpuPreviewTileRegion& region,
                                                const VisibilityRasterPass* visibilityOrNull) noexcept;
    // Emissive triangles plus analytic lights of the ready job's scene.
    [[nodiscard]] foundation::uint32 GetLightCount() const noexcept;
    // Borrow the job's failure summary for the current camera history. Unsupported when the kernel declares none.
    [[nodiscard]] rhi::RasterStatus GetFailures(rhi::BufferHandle& outBuffer) const noexcept;
    // Stage a camera with the pass's effective display exposure and sample limit; zero disables either. The camera's
    // samples read externalInputs, which fill the slots that Initialize's invocation filled.
    [[nodiscard]] rhi::RasterStatus PrepareCamera(
        const ViewDescription& camera,
        foundation::uint64 revision,
        foundation::float32 toneMappingExposure,
        foundation::uint32 accumulationSamples,
        const foundation::StaticArray<GpuPreviewGraphBuffer, content::render_graph_format::MAX_PASS_EXTERNAL_INPUTS>&
            externalInputs) noexcept;
    [[nodiscard]] rhi::RasterStatus PollCamera() noexcept;
    void CommitCamera() noexcept;
    void DiscardCamera() noexcept;

private:
    Renderer* mContextOrNull = nullptr;
    GpuPreview mJob{};
};
} // namespace ludus::graphics::renderer::internal
