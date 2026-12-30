#pragma once

#include <ludus/foundation/base/types.h>

#include <ludus/foundation/base/pointer.hpp>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/containers/static_array.hpp>

#include <ludus/content/render_graph_format/cpu_artifact.h>

#include <ludus/graphics/render_graph_cpu/executor.hpp>
#include <ludus/graphics/render_graph_cpu/kernel.hpp>
#include <ludus/graphics/render_graph_cpu/resource_store.hpp>
#include <ludus/graphics/render_graph_cpu/status.hpp>
#include <ludus/graphics/renderer/render_graph.hpp>
#include <ludus/graphics/renderer/renderer.hpp>
#include <ludus/graphics/rhi/raster.h>

namespace ludus::graphics::renderer
{
/// Default host memory ceiling of one CpuRayScene::Prepare, 1 GiB.
inline constexpr foundation::usize DEFAULT_CPU_RAY_SCENE_BYTES = 1073741824;
/// Callback sets one linked ray kernel can hold; CpuRayPassDescription::Program is below it.
inline constexpr foundation::uint32 MAX_CPU_RAY_PROGRAMS = 16;

/// One frozen World scene in the host storage that CPU-compiled scene compute kernels read.
///
/// Preparation runs the same freeze, validation, hierarchy build and packing as RenderGraph's GPU ray passes, so both
/// devices trace identical scene words, texels, light tables and World-feature tables. It creates no RHI device and
/// opens no window.
///
/// @note Not thread-safe. Prepare may run on any one thread; Publish and destruction belong to the store's thread.
class CpuRayScene final
{
public:
    /// Construct an empty scene without allocating.
    CpuRayScene() noexcept;
    /// End the scene's leases and retire its resources.
    ~CpuRayScene() noexcept;
    /// Scenes own store resources and cannot be copied.
    CpuRayScene(const CpuRayScene&) = delete;
    /// Scenes cannot be copied.
    CpuRayScene& operator=(const CpuRayScene&) = delete;
    /// Passes refer to their scene, so it cannot move.
    CpuRayScene(CpuRayScene&&) = delete;
    /// Scenes cannot move.
    CpuRayScene& operator=(CpuRayScene&&) = delete;

    /// Freeze, validate and pack one scene revision.
    ///
    /// The kernel must have been cooked with the scene query providers that this scene needs (Analytic, Voxel or
    /// Field), as for a GPU graph; the renderer cannot read them back from the native library.
    /// @param scene Borrowed World extraction; read only during the call, so InputRetentionOrNull is ignored.
    /// SourceGeneration seeds sampling exactly as on the GPU. DiagnosticsOrNull receives rejection details.
    /// @param shouldPackVisibility Include the raster instance and primitive lookup for visibility consumers.
    /// @param byteBudget Ceiling on host bytes held during preparation.
    /// @return Ready, InvalidState when already prepared, or the GPU path's rejection: InvalidDescription, Unsupported,
    /// CapacityExceeded or OutOfMemory. A failure leaves the scene empty.
    [[nodiscard]] rhi::RasterStatus Prepare(const RenderGraphSceneDescription& scene,
                                            foundation::usize byteBudget = DEFAULT_CPU_RAY_SCENE_BYTES,
                                            bool shouldPackVisibility = false) noexcept;
    /// Write the packed scene to store resources once, then free the packing memory.
    /// @param inoutStore Initialized store that outlives this scene.
    /// @return Success, NotInitialized before Prepare, AlreadyInitialized after a successful Publish, or the store's
    /// failure. A failure publishes nothing and may be retried.
    [[nodiscard]] render_graph_cpu::CpuGraphStatus Publish(render_graph_cpu::CpuResourceStore& inoutStore) noexcept;
    /// Whether Publish succeeded, so passes can bind the scene.
    [[nodiscard]] bool IsPublished() const noexcept;

private:
    friend class CpuRayPass;
    struct State;
    foundation::core::UniquePtr<State> mState;
};

/// Launch and settings of one scene compute pass, the values a cooked Pass record gives the GPU.
struct CpuRayPassDescription final
{
    ViewDescription Camera{};             ///< Frozen camera of an image launch; ignored for WorkItemCount.
    foundation::uint32 Width = 0;         ///< Image launch width in pixels; zero with WorkItemCount.
    foundation::uint32 Height = 0;        ///< Image launch height in pixels; zero with WorkItemCount.
    foundation::uint32 WorkItemCount = 0; ///< Buffer-only launch items; zero launches the image.
    /// Callback set in the linked kernel: `ray_program` of the pass in the CPU package report.
    foundation::uint32 Program = 0;
    /// Samples averaged into colors, after which a dispatch adds nothing. Zero writes each sample by itself.
    foundation::uint32 AccumulationSamples = 0;
    foundation::float32 ToneMappingExposure = 0; ///< Exposure of a built-in resolve; zero leaves linear color.
    bool ShouldUsePbrNeutral = false;            ///< Apply PBR Neutral instead of Reinhard when exposure is positive.
};

/// Graph resource that a pass binds by its shader name.
struct CpuRayBinding final
{
    const char* NameOrNull = nullptr; ///< Kernel parameter, for example `LudusPrivateGraphBuffer0`; required.
    render_graph_cpu::CpuPassBinding Binding = {}; ///< Resource versions, range or sampler.
};

/// One authored ray pass as a dispatch of its CPU-compiled kernel.
///
/// The kernel is the Compute wrapper that the GPU runs: it holds the launch, closest-hit, any-hit and miss callbacks,
/// the ComputeBvh or TriangleLoop traversal chosen at cook time and the pass's query budgets. This class supplies the
/// frozen uniforms and scene, owns the sample accumulation, output colors and failure counts, and leaves every other
/// graph resource to the caller.
///
/// Use it once per sample: Encode, run a plan that contains the pass and exports GetOutputs, then Commit. A failed or
/// abandoned plan needs no cleanup; Encode the pass again.
///
/// @note Not thread-safe; use it on the store's owner thread.
class CpuRayPass final
{
public:
    /// Construct an empty pass without allocating.
    CpuRayPass() noexcept = default;
    /// End the pass's leases and retire its resources.
    ~CpuRayPass() noexcept;
    /// Passes own store resources and cannot be copied.
    CpuRayPass(const CpuRayPass&) = delete;
    /// Passes cannot be copied.
    CpuRayPass& operator=(const CpuRayPass&) = delete;
    /// An encoded pass borrows this object's bindings, so it cannot move.
    CpuRayPass(CpuRayPass&&) = delete;
    /// Passes cannot move.
    CpuRayPass& operator=(CpuRayPass&&) = delete;

    /// Validate the launch and create the pass's resources with an empty sample history.
    /// @param inoutStore Store the scene was published to. It outlives this pass.
    /// @param scene Published scene, which outlives this pass.
    /// @param kernel Prepared kernel of this pass, which outlives this pass.
    /// @param description Launch and settings. A camera change needs a new pass, which restarts its samples.
    /// @return Success; AlreadyInitialized; NotInitialized for an unpublished scene or unprepared kernel; or
    /// InvalidArgument for an extent, program, sample count or camera that the GPU path also rejects (only
    /// conventional finite depth is supported). InvalidArgument also covers a scene in another store.
    [[nodiscard]] render_graph_cpu::CpuGraphStatus Initialize(render_graph_cpu::CpuResourceStore& inoutStore,
                                                              const CpuRayScene& scene,
                                                              const render_graph_cpu::CpuKernel& kernel,
                                                              const CpuRayPassDescription& description) noexcept;
    /// Bind every kernel parameter for the next sample.
    /// @param bindings Graph resources by name. A graph buffer that the pass does not use may be omitted; the kernel
    /// then sees 16 zero bytes, as on the GPU.
    /// @param shouldReset Start with empty history. Prior samples remain readable until Commit.
    /// @param outPass Dispatch that borrows this object until the next Encode; unchanged on failure.
    /// @return Success, NotInitialized, or InvalidBinding when bindings names an unknown or renderer-owned parameter or
    /// leaves one unbound. GetFailedParameter then names it.
    [[nodiscard]] render_graph_cpu::CpuGraphStatus Encode(foundation::BorrowedView<const CpuRayBinding> bindings,
                                                          render_graph_cpu::CpuPass& outPass,
                                                          bool shouldReset = false) noexcept;
    /// Versions the encoded pass writes that its plan must export, valid until the next Encode.
    [[nodiscard]] foundation::BorrowedView<const render_graph_cpu::CpuResourceVersion> GetOutputs() const noexcept;
    /// Float4 display buffer written by the encoded dispatch, for a resolve in the same plan.
    /// Not a caller lease. Returns an empty version before encoding or after commit.
    [[nodiscard]] render_graph_cpu::CpuResourceVersion GetEncodedColors() const noexcept;
    /// Adopt the exported outputs after the plan succeeded and release the previous sample's.
    /// @return Success, NotInitialized without an encoded pass, or InvalidVersion when the plan did not export them.
    [[nodiscard]] render_graph_cpu::CpuGraphStatus Commit() noexcept;

    /// Sample accumulation after the last committed sample, in the layout of RenderGraph::GetAccumulation:
    /// RENDER_GRAPH_ACCUMULATION_WORDS float4 values per pixel, whose first holds the raw linear RGB sum and the
    /// uint32 sample count in W. Without AccumulationSamples, RGB is the latest sample alone.
    /// @return The version, or CPU_NO_VERSION before the first Commit. This pass keeps its lease until the next Commit.
    [[nodiscard]] render_graph_cpu::CpuResourceVersion GetAccumulation() const noexcept;
    /// Color image of the last committed sample, one float4 per pixel in rows. RGB is clamped to [0,1] as the GPU
    /// kernel writes it, tone mapped when ToneMappingExposure is positive, and magenta where a query failed.
    /// @return The version, or CPU_NO_VERSION before the first Commit. This pass keeps its lease until the next Commit.
    [[nodiscard]] render_graph_cpu::CpuResourceVersion GetColors() const noexcept;
    /// Count the pixels or work items that failed in the committed history, by reason, as RenderGraph::PollRayFailures
    /// does.
    /// @param outFailures Unchanged on failure.
    /// @return Success, NotInitialized before the first Commit or without a failure summary, or the store's failure.
    [[nodiscard]] render_graph_cpu::CpuGraphStatus ReadFailures(RenderGraphRayFailures& outFailures) const noexcept;
    /// Name of the parameter that the last failed Encode rejected, or null. It lasts until the next Encode, and for a
    /// name that the caller passed, no longer than the caller's string.
    [[nodiscard]] const char* GetFailedParameterOrNull() const noexcept;

private:
    /// Kernel buffer that this pass creates, with the state of its committed and encoded contents.
    struct OwnedBuffer final
    {
        /// Buffer in the pass's store.
        render_graph_cpu::CpuResource Resource{};
        /// Leased contents; CPU_NO_VERSION reads zeros.
        foundation::uint32 Version = render_graph_cpu::CPU_NO_VERSION;
        /// Version that the encoded pass writes.
        foundation::uint32 EncodedVersion = render_graph_cpu::CPU_NO_VERSION;
        /// Kernel binding index.
        foundation::uint32 Parameter = render_graph_cpu::CPU_NO_INDEX;
    };
    /// Fixed scene or settings input of one kernel parameter.
    struct ConstantInput final
    {
        /// Kernel binding index.
        foundation::uint32 Parameter = render_graph_cpu::CPU_NO_INDEX;
        /// Leased range that every encoded pass reads.
        render_graph_cpu::CpuPassBinding Binding{};
    };
    // Accumulation, colors and the failure summary, which keep their contents between samples.
    static constexpr foundation::usize OUTPUT_COUNT = 3;
    // The outputs, then one zeroed placeholder for each private graph buffer.
    static constexpr foundation::usize OWNED_BUFFER_COUNT = 5;
    // Parameters, scene words, texels, sky, aerial perspective and the LTC table: fixed for the pass's lifetime.
    static constexpr foundation::usize CONSTANT_INPUT_COUNT = 6;
    using BindingArray =
        foundation::StaticArray<render_graph_cpu::CpuPassBinding, content::render_graph_format::MAX_CPU_BINDINGS>;
    using BoundFlags = foundation::StaticArray<bool, content::render_graph_format::MAX_CPU_BINDINGS>;

    [[nodiscard]] render_graph_cpu::CpuGraphStatus createResources(const CpuRayPassDescription& description) noexcept;
    [[nodiscard]] render_graph_cpu::CpuGraphStatus createConstantInputs(const void* uniform,
                                                                        foundation::usize uniformBytes) noexcept;
    [[nodiscard]] render_graph_cpu::CpuGraphStatus createOwnedBuffers(foundation::usize pixelCount) noexcept;
    [[nodiscard]] bool isRendererOwned(foundation::uint32 parameter) const noexcept;
    void bindOwned(BoundFlags& inoutIsBound, bool shouldReset) noexcept;
    void release() noexcept;

    render_graph_cpu::CpuResourceStore* mStoreOrNull = nullptr;
    const CpuRayScene* mSceneOrNull = nullptr;
    const render_graph_cpu::CpuKernel* mKernelOrNull = nullptr;
    render_graph_cpu::CpuResourceVersion mParameters{};
    render_graph_cpu::CpuResourceVersion mLtcTable{};
    foundation::StaticArray<ConstantInput, CONSTANT_INPUT_COUNT> mConstantInputs{};
    foundation::StaticArray<OwnedBuffer, OWNED_BUFFER_COUNT> mBuffers{};
    foundation::StaticArray<render_graph_cpu::CpuResourceVersion, OUTPUT_COUNT> mOutputs{};
    foundation::usize mOutputCount = 0;
    BindingArray mBindings{};
    foundation::StaticArray<foundation::uint32, content::render_graph_format::CPU_GROUP_RANGE_DIMENSIONS>
        mGroupCounts{};
    const char* mFailedParameterOrNull = nullptr;
};
} // namespace ludus::graphics::renderer
