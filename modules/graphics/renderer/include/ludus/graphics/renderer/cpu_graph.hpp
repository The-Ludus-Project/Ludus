#pragma once

#include <ludus/foundation/base/pointer.hpp>
#include <ludus/foundation/base/types.h>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/threading/jobs.hpp>

#include <ludus/graphics/render_graph_cpu/executor.hpp>
#include <ludus/graphics/render_graph_cpu/raster.hpp>
#include <ludus/graphics/renderer/cpu_ray.hpp>

namespace ludus::graphics::renderer
{
/// Logical resource of a selected CPU configuration. No device handles or host addresses are serialized.
struct CpuGraphResource final
{
    render_graph_cpu::CpuTextureDescription Texture{}; ///< Resolved extent and exact format for images.
    foundation::usize BufferBytes = 0; ///< Nonzero for a persistent graph Buffer, initially zero-filled.
    bool IsExported = false;           ///< Keep the final image available to ReadOutput.
    /// Optional initial contents, copied during Prepare. A missing import cannot satisfy a Load.
    foundation::BorrowedView<const foundation::uint8> Initial;
};

/// A graph resource bound to a named shader parameter. Names are borrowed until the graph is destroyed or replaced.
struct CpuGraphBinding final
{
    const char* NameOrNull = nullptr;                             ///< Required reflected name.
    foundation::uint32 Resource = render_graph_cpu::CPU_NO_INDEX; ///< Index in the selected resource table.
    bool IsWritable = false;                                      ///< Produce the next version of a persistent Buffer.
};

/// One physical pass in the selected serial order. The scene kernel owns its fused Accumulate and ToneMap.
/// All kernels are prepared by the trusted host and must outlive the graph.
struct CpuGraphOperation final
{
    foundation::uint32 Color =
        render_graph_cpu::CPU_NO_INDEX; ///< Color resource index, absent for depth or work items.
    foundation::uint32 Depth = render_graph_cpu::CPU_NO_INDEX;   ///< Required depth attachment for raster.
    bool ShouldLoadColor = false;                                ///< Raster load instead of clear.
    bool ShouldLoadDepth = false;                                ///< Raster depth load instead of clear.
    const render_graph_cpu::CpuKernel* VertexOrNull = nullptr;   ///< RendererStatic vertex kernel for raster.
    const render_graph_cpu::CpuKernel* FragmentOrNull = nullptr; ///< Matching fragment kernel for raster.
    render_graph_cpu::CpuRasterState Raster{};                   ///< Selected fixed-function recipe.
    const render_graph_cpu::CpuKernel* ComputeOrNull = nullptr;  ///< Scene kernel instead of a raster pair.
    /// Scene groups requested by this dispatch. Geometry is mandatory. The host scene must supply every group.
    content::render_graph_format::SceneDataValue SceneData = content::render_graph_format::SCENE_DATA_ALL;
    CpuRayPassDescription Launch{}; ///< Program, samples, curve and work items. Prepare sets image size and camera.
    foundation::BorrowedView<const CpuGraphBinding> Bindings; ///< Ordered graph inputs, copied by Prepare.
};

/// One frame request. No change to the selected executor or configuration is possible between passes.
struct CpuGraphFrame final
{
    bool ShouldReset = false; ///< Discard history and persistent changes only if this frame succeeds.
    foundation::threading::JobSystem* JobSystemOrNull = nullptr; ///< Optional borrowed workers, joined before return.
    render_graph_cpu::CpuProgress Progress{};                    ///< Reports joined dispatches, draws and resolves.
    render_graph_cpu::CpuCancellation Cancellation{}; ///< Cooperative cancellation, including before publication.
};

/// Single-owner, synchronous CPU execution of a frozen World and selected configuration. No RHI device is needed.
/// Prepare a replacement for a new size or scene. A failed replacement leaves the current instance intact.
class CpuRenderGraph final
{
public:
    /// Create an unprepared graph.
    CpuRenderGraph() noexcept;
    /// Retire all resources on the owner thread.
    ~CpuRenderGraph() noexcept;
    /// Graphs own the committed history.
    CpuRenderGraph(const CpuRenderGraph&) = delete;
    /// Graphs cannot share ownership of history.
    CpuRenderGraph& operator=(const CpuRenderGraph&) = delete;

    /// Freeze scene and camera, bind ordered operations and allocate a bounded store. Views are consumed during
    /// the call except for kernel and name lifetimes above. Returns Success or an input, storage or capability error.
    [[nodiscard]] render_graph_cpu::CpuGraphStatus
    Prepare(const RenderGraphSceneDescription& scene,
            const ViewDescription& camera,
            foundation::BorrowedView<const CpuGraphResource> resources,
            foundation::BorrowedView<const CpuGraphOperation> operations,
            const render_graph_cpu::CpuResourceStoreLimits& limits = {}) noexcept;
    /// Execute one frame and publish all outputs and history together. Failure preserves the last frame.
    /// outReport includes completed physical passes and the failing pass, if known.
    [[nodiscard]] render_graph_cpu::CpuGraphStatus Execute(const CpuGraphFrame& frame,
                                                           render_graph_cpu::CpuExecutionReport& outReport) noexcept;
    /// Copy a committed export, or a persistent Buffer, to exactly sized caller storage. Failure preserves it.
    [[nodiscard]] render_graph_cpu::CpuGraphStatus
    ReadOutput(foundation::uint32 resource, foundation::BorrowedView<foundation::uint8> outBytes) const noexcept;
    /// Copy the committed raw accumulation words for an image dispatch by operation index. Failure preserves output.
    [[nodiscard]] render_graph_cpu::CpuGraphStatus
    ReadAccumulation(foundation::uint32 operation, foundation::BorrowedView<foundation::uint8> outBytes) const noexcept;
    /// Read scene query and authored pixel failures for a committed scene dispatch by operation index.
    /// Returns Success, NotInitialized before the first commit or InvalidArgument for a non-dispatch.
    /// Failure leaves outFailures unchanged.
    [[nodiscard]] render_graph_cpu::CpuGraphStatus ReadFailures(foundation::uint32 operation,
                                                                RenderGraphRayFailures& outFailures) const noexcept;
    /// Number of committed frames since the last successful reset, counting the reset frame as one.
    [[nodiscard]] foundation::uint64 GetFrameCount() const noexcept;
    /// Store usage, including leased exports and retained storage, or zero before preparation.
    [[nodiscard]] render_graph_cpu::CpuResourceStoreSnapshot GetStorage() const noexcept;

private:
    struct State;
    foundation::core::UniquePtr<State> mState;
};
} // namespace ludus::graphics::renderer
