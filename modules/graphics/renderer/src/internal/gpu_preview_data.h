#pragma once

#include "../../shaders/renderer_gpu_preview_layout.h"
#include "gpu_denoiser.h"
#include "gpu_preview_camera.h"
#include "reference_build_stop.h"
#include "reference_data.h"
#include "render_graph_storage.h"

#include <ludus/foundation/base/pointer.hpp>
#include <ludus/foundation/base/types.h>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/matrix.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/foundation/threading/worker_queue.hpp>
#include <ludus/graphics/renderer/gpu_preview.hpp>
#include <ludus/graphics/renderer/render_graph.hpp>
#include <ludus/graphics/renderer/renderer.hpp>
#include <ludus/graphics/rhi/compute.h>
#include <ludus/graphics/rhi/frame_producer.h>
#include <ludus/graphics/rhi/graph.h>

#include <atomic>

namespace ludus::graphics::renderer::internal
{
// Current, candidate and idle scene generations can coexist while submitted work retires.
inline constexpr usize GPU_PREVIEW_RETAINED_SCENE_COUNT = 3;
inline constexpr usize GPU_PREVIEW_JOB_COUNT =
    content::render_graph_format::MAX_RAY_PASSES * (GPU_PREVIEW_RETAINED_SCENE_COUNT + 1);
inline constexpr usize GPU_GRAPH_BUFFER_COUNT = 2;
inline constexpr foundation::usize GRAPH_FAILURE_BYTES = LUDUS_GRAPH_FAILURE_WORDS * sizeof(foundation::uint32);
static_assert(sizeof(foundation::uint32) == LUDUS_GRAPH_FAILURE_WORD_BYTES);
/// Every compute binding of one job: the frozen ABI, visibility textures, structured storage, the
/// ray path capture buffer of a diagnostic capture-variant kernel, the aerial perspective table, the LTC table, the
/// failure summary, the Atmosphere sky and, last, the read-only external inputs.
inline constexpr usize GPU_PREVIEW_COMPUTE_BINDING_CAPACITY =
    LUDUS_GRAPH_VISIBILITY_BINDING_COUNT + content::render_graph_format::MAX_STORAGE_BUFFERS +
    content::render_graph_format::MAX_SHADER_TEXTURES + content::render_graph_format::MAX_SAMPLED_TEXTURES +
    LUDUS_GRAPH_LTC_TABLE_BINDING_COUNT + LUDUS_GRAPH_FAILURE_BINDING_COUNT + LUDUS_GRAPH_WORLD_TABLE_BINDING_COUNT +
    content::render_graph_format::MAX_PASS_EXTERNAL_INPUTS + 2;
/// Storage bound to each external input slot of one job.
using GpuPreviewExternalInputs =
    StaticArray<GpuPreviewGraphBuffer, content::render_graph_format::MAX_PASS_EXTERNAL_INPUTS>;
/// The presentation quad's four float2 corners and six uint16 indices.
inline constexpr usize GPU_PREVIEW_QUAD_BYTES = 44;
/// Component of GpuPreviewUniform::Sampling holding an Accumulate sample limit; zero outputs individual samples.
inline constexpr usize GPU_PREVIEW_SAMPLE_LIMIT_COMPONENT = 3;
/// Components of GpuPreviewUniform::Tile: origin x, y, then exclusive end x, y.
inline constexpr usize GPU_PREVIEW_TILE_COMPONENT_COUNT = 4;
struct GpuPreviewUniform final
{
    /// Clip to eye-relative world: world axes with the origin at CameraPositionWorld.xyz (ReferenceJob::ClipToEye).
    /// Kernels build camera rays from it and add the eye last; graph kernels rebuild the world-space
    /// RayLaunch::CameraClipToWorld from both.
    math::Matrix4 ClipToEye;
    math::Vector4 CameraPositionWorld;
    uint32 Dimensions[4]{};
    uint32 Offsets[4]{};
    uint32 Counts[4]{};
    uint32 Sampling[4]{};
    math::Vector4 Environment;
    math::Vector4 Options;
    math::Vector4 BoundsMinimumWorld;
    math::Vector4 BoundsMaximumWorld;
    uint32 SurfaceLayout[4]{};
    /// Dispatched pixel region: origin x, y, then exclusive end x, y, at most Dimensions x, y. The whole image
    /// unless a tiled capture selects one band (GpuPreviewTiles).
    uint32 Tile[GPU_PREVIEW_TILE_COMPONENT_COUNT]{};
};
static_assert(sizeof(GpuPreviewUniform) == LUDUS_GPU_PREVIEW_PARAMETERS_BYTES);

/// Buffer-only launches fold the requested item count into bounded rows independently of image dimensions.
LUDUS_INLINE uint32 GetSceneWorkRowWidth(uint32 workItemCount) noexcept
{
    return math::Min(workItemCount, uint32{LUDUS_GPU_PREVIEW_SCENE_WORK_ROW_WIDTH});
}

LUDUS_INLINE uint32 GetSceneWorkRowCount(uint32 workItemCount) noexcept
{
    return (workItemCount - 1) / GetSceneWorkRowWidth(workItemCount) + 1;
}
/// Components of GpuPreviewUniform::Tile.
inline constexpr usize GPU_PREVIEW_TILE_ORIGIN_X = 0;
inline constexpr usize GPU_PREVIEW_TILE_ORIGIN_Y = 1;
inline constexpr usize GPU_PREVIEW_TILE_END_X = 2;
inline constexpr usize GPU_PREVIEW_TILE_END_Y = 3;
/// One band of a tiled ray sample: a rectangle of cells of a Columns x Rows grid laid over the image. Expressed in
/// cells rather than pixels, so passes with different extents dispatch the same part of the image. The default is
/// the whole image.
struct GpuPreviewTileRegion final
{
    uint32 Columns = 1;
    uint32 Rows = 1;
    uint32 ColumnOrigin = 0;
    uint32 RowOrigin = 0;
    uint32 ColumnEnd = 1; ///< Exclusive.
    uint32 RowEnd = 1;    ///< Exclusive.
    [[nodiscard]] bool operator==(const GpuPreviewTileRegion& other) const noexcept = default;
    /// Whether the region covers the image, so no uniform copy is needed.
    [[nodiscard]] LUDUS_INLINE bool IsWhole() const noexcept
    {
        return ColumnOrigin == 0 && RowOrigin == 0 && ColumnEnd == Columns && RowEnd == Rows;
    }
};
/// The band that starts at cell `firstCell`, in row-major order, of a columns x rows grid and holds at most
/// `cells` cells: whole grid rows when it starts a row and they fit, otherwise part of one row.
/// @pre firstCell is inside the grid and cells is at least one.
[[nodiscard]] LUDUS_INLINE GpuPreviewTileRegion
MakeGpuPreviewTileRegion(uint32 columns,
                         // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the grid, then its cells.
                         uint32 rows,
                         uint32 firstCell,
                         uint32 cells) noexcept
{
    const uint32 column = firstCell % columns;
    const uint32 row = firstCell / columns;
    const bool hasWholeRows = column == 0 && cells >= columns;
    return
    {
        .Columns = columns,
        .Rows = rows,
        .ColumnOrigin = column,
        .RowOrigin = row,
        .ColumnEnd = hasWholeRows == true ? columns : column + math::Min(cells, columns - column),
        .RowEnd = row + (hasWholeRows == true ? math::Min(cells / columns, rows - row) : 1),
    };
}
/// The cell after a region, in row-major order; zero after the grid's last cell.
[[nodiscard]] LUDUS_INLINE uint32 GetNextGpuPreviewTileCell(const GpuPreviewTileRegion& region) noexcept
{
    const uint32 next = (region.RowEnd - 1) * region.Columns + region.ColumnEnd;
    return next < region.Columns * region.Rows ? next : 0;
}
/// Select a region of a width x height image in a uniform's Tile. Cell edges are floor(cell * extent / cells), so
/// regions that partition the grid partition the pixels; a region may be empty when the grid is finer than the
/// image, and its dispatch then returns without work.
LUDUS_INLINE void SetGpuPreviewTile(GpuPreviewUniform& inoutUniform, const GpuPreviewTileRegion& region) noexcept
{
    const uint64 width = inoutUniform.Dimensions[0];
    const uint64 height = inoutUniform.Dimensions[1];
    inoutUniform.Tile[GPU_PREVIEW_TILE_ORIGIN_X] = static_cast<uint32>(width * region.ColumnOrigin / region.Columns);
    inoutUniform.Tile[GPU_PREVIEW_TILE_ORIGIN_Y] = static_cast<uint32>(height * region.RowOrigin / region.Rows);
    inoutUniform.Tile[GPU_PREVIEW_TILE_END_X] = static_cast<uint32>(width * region.ColumnEnd / region.Columns);
    inoutUniform.Tile[GPU_PREVIEW_TILE_END_Y] = static_cast<uint32>(height * region.RowEnd / region.Rows);
}
/// Write the uniform fields that follow a capture's view rather than its scene: the camera (WorldToClip through
/// clipToEye, CameraPosition, OrthographicCamera), the extent with the dispatched band derived from it, and the
/// target samples. PackGpuScene writes them for the capture it packs; a job reusing a scene packed for another
/// capture writes its own over the packed uniform.
/// @param clipToEye Eye-relative clip inverse of description's camera (ReferenceJob::ClipToEye after
/// PrepareReferenceCamera).
void WriteGpuPreviewCaptureUniform(const ReferenceCaptureDescription& description,
                                   const math::Matrix4& clipToEye,
                                   GpuPreviewUniform& inoutUniform) noexcept;
/// Fields that one graph pass sets on its scene's uniform, for a GPU job and a CPU dispatch alike.
struct GraphInvocationUniform final
{
    uint32 Program = 0;             ///< Pass::RayProgram, which selects the callback set in the linked kernel.
    uint32 AccumulationSamples = 0; ///< Sample limit; zero writes individual samples.
    uint32 WorkItemCount = 0;       ///< Buffer-only launch items; zero for an image launch.
    float32 ToneMappingExposure = 0;
};
/// Select a graph pass on a packed scene uniform whose program and work fields are still zero.
LUDUS_INLINE void WriteGraphInvocationUniform(const GraphInvocationUniform& invocation,
                                              GpuPreviewUniform& inoutUniform) noexcept
{
    inoutUniform.Sampling[2] |= invocation.Program << LUDUS_GRAPH_PASS_INDEX_SHIFT;
    inoutUniform.Sampling[GPU_PREVIEW_SAMPLE_LIMIT_COMPONENT] = invocation.AccumulationSamples;
    inoutUniform.Options.Y = invocation.ToneMappingExposure;
    if (invocation.WorkItemCount != 0)
    {
        inoutUniform.Sampling[2] |= LUDUS_GPU_PREVIEW_SCENE_WORK_FLAG;
        inoutUniform.Dimensions[LUDUS_GPU_PREVIEW_ROULETTE_OR_WORK_COUNT_COMPONENT] = invocation.WorkItemCount;
    }
}
/// The band a tiled ray sample (RenderGraph::SetRayTileGrid) dispatches next: a copy of the job's uniform whose
/// Tile selects Region, and compute bindings that read that copy. Each band is dispatched in its own
/// submission, so a long sample stays under the GPU watchdog. Only the next band is held: the RHI bounds live
/// buffers and binding descriptors per kind, so one copy per band would not scale to a fine grid.
/// The previous band's copy retires with its producer, which completes before the next frame is encoded. Built
/// from the committed camera's uniform; a camera commit or a dropped job releases it. Owner thread only.
struct GpuPreviewTiles final
{
    GpuPreviewTileRegion Region{};
    rhi::BufferHandle Parameters{};
    rhi::BindingSetHandle Bindings{};
    bool HasBindings = false;
};
/// Output of one GpuPreviewRecord::Output slot.
struct GpuFrameRecord final
{
    rhi::TextureHandle Texture{};
    /// Accumulated samples in the published image.
    uint32 Samples = 0;
};
/// A job's slot in GpuPreviewState::Scenes when it holds no uploaded scene.
inline constexpr usize NO_GPU_PREVIEW_SCENE = ~usize{0};
/// One uploaded packed scene: triangles, BVH, emitters, surfaces, lights, environment, texels and
/// native geometry. The ray jobs of one graph update that read the same scene data reference one
/// record, so the scene is stored and charged to the preview and RHI budgets once. The last job
/// dropped releases it, after its own producers retired.
/// Byte ranges of a graph scene's World-feature tables in its Data buffer; zero bytes when the scene has none.
struct GpuPreviewWorldTables final
{
    usize AerialPerspectiveOffset = 0;
    usize AerialPerspectiveBytes = 0;
    usize AtmosphereSkyOffset = 0;
    usize AtmosphereSkyBytes = 0;
};
struct GpuPreviewSceneRecord final
{
    usize References = 0;
    /// The job that owns this record still awaits its scene's CPU preparation; sharing jobs wait for it. Set
    /// when the job is reserved, with SceneData and Capture, so a sharing job can join before the scene exists.
    bool IsPreparing = false;
    /// Why the owning job's creation failed or was abandoned while preparing; sharing jobs fail with it.
    rhi::RasterStatus PreparationFailure = rhi::RasterStatus::Ready;
    rhi::BufferHandle Data{};
    rhi::BufferHandle Texels{};
    rhi::RayGeometryHandle NativeGeometry{};
    bool HasNativeGeometry = false;
    usize DataBytes = 0;
    usize TexelBytes = 0;
    /// Texel bytes packing copied beside the frozen scene; zero when its frozen words uploaded in place.
    usize TexelScratchBytes = 0;
    /// Data, texels and native geometry bytes, charged to GpuPreviewState::GpuBytes once.
    usize GpuBytes = 0;
    /// Scene data groups the record was packed from; a sharing job must request the same groups.
    uint32 SceneData = 0;
    /// Scene content consistency check for sharing jobs, alongside the exact sizes.
    uint64 FingerprintLow = 0;
    uint64 FingerprintHigh = 0;
    /// Capture the record was packed for. A sharing job whose capture differs at most in its view (camera, extent
    /// and target samples; AreSceneCapturesEqual) reuses PackedUniform, with its own view fields, and the sizes
    /// above instead of rebuilding, fingerprinting and packing the same CPU scene.
    ReferenceCaptureDescription Capture{};
    /// Uniform PackGpuScene produced for Capture, before any job-specific view or invocation fields.
    GpuPreviewUniform PackedUniform{};
    /// Peak CPU bytes of the scene built for Capture; a reusing job is admitted against the same bound.
    usize SceneCpuBytes = 0;
    /// World-feature table ranges packed with the scene; a reusing job binds the same ranges.
    GpuPreviewWorldTables WorldTables{};
};
/// Graph ray scenes with at least this many frozen triangles finish their CPU preparation on the preview's worker
/// lane (GpuPreviewState::Worker): BVH, emitter selection, environment distribution, camera, fingerprint and
/// packing. A large World's BVH takes seconds, which the caller's thread (the editor's GUI thread) must not wait
/// for. Smaller scenes finish on the caller's thread, where a worker round trip would only add a Pending poll.
inline constexpr usize GPU_PREVIEW_WORKER_SCENE_TRIANGLES = usize{1} << 14;
/// Who may touch a handed-off GpuPreviewScenePreparation's scene.
enum class GpuPreviewPreparationStage : uint8
{
    Queued,    ///< Waiting on the worker lane; the owner thread may still cancel it.
    Running,   ///< Claimed by the worker, which runs the stages to the end.
    Cancelled, ///< Claimed by the owner thread before the worker started it; the worker skips it.
};
/// The CPU stages of one job's ray scene after its inputs were frozen or built: for a graph scene the BVH,
/// emitter selection, camera and fingerprint, then for every scene the packed words and World-feature tables.
/// The owner thread fills the inputs, then either runs the stages itself or hands the whole object to the
/// worker lane. A handed-off preparation is read and written only by the worker until its completion runs on
/// the owner thread, except for ShouldCancel. Owned by its job's GpuPreviewCreation; when the job lets go of an
/// unfinished one, the worker's completion destroys it.
struct GpuPreviewScenePreparation final
{
    GpuPreviewScenePreparation() noexcept = default;
    GpuPreviewScenePreparation(const GpuPreviewScenePreparation&) = delete;
    GpuPreviewScenePreparation& operator=(const GpuPreviewScenePreparation&) = delete;
    /// Destroyed on the owner thread, which returns retained caller inputs if no stage did.
    ~GpuPreviewScenePreparation() noexcept
    {
        ReleaseInputs();
    }
    /// Return the caller's retained inputs (RenderGraphInputRetention); owner thread only, once the worker no
    /// longer reads them. Idempotent.
    void ReleaseInputs() noexcept
    {
        if (InputsTokenOrNull != nullptr && ReleaseInputsOrNull != nullptr)
        {
            ReleaseInputsOrNull(InputsTokenOrNull);
        }
        InputsTokenOrNull = nullptr;
        ReleaseInputsOrNull = nullptr;
    }
    /// Owned scene; a graph scene arrives frozen (FreezeMaterialGraphRayScene), or is frozen first from Source,
    /// and leaves finished.
    foundation::core::UniquePtr<ReferenceJob> Scene;
    /// Graph scene still to be frozen on the worker: views into the caller's retained inputs, its World-feature
    /// tables redirected to the owned copies below and its diagnostics to Diagnostics. Meaningless once frozen.
    RenderGraphSceneDescription Source{};
    bool IsSourcePending = false;
    /// Capture the scene is frozen for.
    ReferenceCaptureDescription Capture{};
    Array<math::Vector4> AtmosphereSkyTable;
    Array<math::Vector4> AerialPerspectiveTable;
    /// Token of the caller's retention that keeps Source's inputs alive, and its release.
    void* InputsTokenOrNull = nullptr;
    void (*ReleaseInputsOrNull)(void* tokenOrNull) noexcept = nullptr;
    /// Renderer CPU budget left when the job was reserved; bounds the fingerprint and packing scratch.
    usize CpuRemaining = 0;
    /// Finish and fingerprint a frozen graph scene before packing it.
    bool IsGraphScene = false;
    bool ShouldPackVisibility = false;
    bool ShouldPartitionNativeOpacity = false;
    /// Seeded from the caller's diagnostics after the freeze; the stages add their budget findings.
    SceneShaderDiagnostics Diagnostics{};
    /// Outcome of the stages; Pending until they ran.
    rhi::RasterStatus Result = rhi::RasterStatus::Pending;
    Array<math::Vector4> Data;
    /// Texels PackGpuScene copied; empty when the frozen scene's ShaderTexelWords upload in place.
    Array<math::Vector4> Texels;
    /// Texel words to upload: Texels, or the frozen scene's words, which Scene keeps alive with this preparation.
    BorrowedView<const math::Vector4> TexelView;
    GpuPreviewUniform Uniform{};
    GpuPreviewWorldTables WorldTables{};
    /// Queued until the worker claims it (Running) or the owner thread cancels it first (Cancelled). Only the
    /// side that moves it out of Queued touches Scene afterwards, so a cancelled preparation frees its frozen scene
    /// at once; a running one finishes, and its completion destroys it.
    std::atomic<GpuPreviewPreparationStage> Stage{GpuPreviewPreparationStage::Queued};
    /// Set by the owner thread when no job wants the result; a running preparation stops at its next checkpoint, so
    /// a renderer destroyed meanwhile waits for a short stage rather than a whole BVH build.
    ReferenceBuildStop Stop;
    /// Owner thread only: the preparation was handed to the worker lane.
    bool IsSubmitted = false;
    /// Owner thread only: the stages ran (on this thread, or on the worker with its completion delivered).
    bool IsComplete = false;
    /// Owner thread only: no job holds the preparation any longer, so its completion destroys it.
    bool IsAbandoned = false;
};
/// Run a preparation's CPU stages on the calling thread: freeze a pending source, finish and fingerprint a graph scene,
/// then pack the scene words and append the World-feature tables. It touches no device. Writes Result.
void RunGpuPreviewScenePreparation(GpuPreviewScenePreparation& inoutPreparation) noexcept;
/// Hand an unfinished preparation to the worker's completion, which destroys it, or destroy a finished one.
LUDUS_INLINE void
ReleaseGpuPreviewScenePreparation(foundation::core::UniquePtr<GpuPreviewScenePreparation>& inoutPreparation) noexcept
{
    if (inoutPreparation.Get() == nullptr)
    {
        return;
    }
    if (inoutPreparation->IsSubmitted == false || inoutPreparation->IsComplete == true)
    {
        inoutPreparation.Reset();
        return;
    }
    inoutPreparation->Stop.IsRequested.store(true, std::memory_order_relaxed);
    GpuPreviewPreparationStage expected = GpuPreviewPreparationStage::Queued;
    if (inoutPreparation->Stage.compare_exchange_strong(expected,
                                                        GpuPreviewPreparationStage::Cancelled,
                                                        std::memory_order_acq_rel) == true)
    {
        // The worker will not read the scene or the caller's inputs now; release them instead of holding them
        // until its turn.
        inoutPreparation->Scene.Reset();
        inoutPreparation->ReleaseInputs();
    }
    inoutPreparation->IsAbandoned = true;
    // Ownership passes to the worker lane: CompleteGpuPreviewScenePreparation deletes it on the owner thread.
    static_cast<void>(inoutPreparation.Release());
}
/// What a reserved job still needs to create its GPU resources once its ray scene is ready: its own
/// preparation, or the packed scene of the record it shares. The invocation's borrowed buffer view is copied, and
/// its scene source is resolved to SharedScene. Owner thread only.
struct GpuPreviewCreation final
{
    GpuPreviewCreation() noexcept = default;
    GpuPreviewCreation(const GpuPreviewCreation&) = delete;
    GpuPreviewCreation& operator=(const GpuPreviewCreation&) = delete;
    ~GpuPreviewCreation() noexcept
    {
        ReleaseGpuPreviewScenePreparation(Preparation);
    }
    ReferenceCaptureDescription Description{};
    GpuPreviewGraphInvocation Invocation{};
    bool HasInvocation = false;
    StaticArray<GpuPreviewGraphBuffer, GPU_GRAPH_BUFFER_COUNT> Buffers{};
    /// Record this job shares, or NO_GPU_PREVIEW_SCENE when the job owns its record.
    usize SharedScene = NO_GPU_PREVIEW_SCENE;
    /// The shared record's capture packs the same scene as Description, so its packed words are reused with this
    /// job's view fields; Preparation is null.
    bool ShouldReusePackedScene = false;
    /// Eye-relative clip inverse of Description's camera when ShouldReusePackedScene; a preparation computes its own.
    math::Matrix4 ClipToEye{};
    /// Renderer CPU budget left when the job was reserved.
    usize CpuRemaining = 0;
    /// Caller diagnostics of a graph scene, which outlive the owned job; null selects LocalDiagnostics.
    SceneShaderDiagnostics* DiagnosticsOrNull = nullptr;
    SceneShaderDiagnostics LocalDiagnostics{};
    foundation::core::UniquePtr<GpuPreviewScenePreparation> Preparation;
};
struct GpuPreviewShaderTexture final
{
    rhi::TextureHandle Texture{};
    rhi::TextureViewHandle View{};
    bool HasView = false;
};
struct GpuPreviewRecord final
{
    /// Referenced GpuPreviewState::Scenes slot; Data, Texels and NativeGeometry below copy its handles.
    usize Scene = NO_GPU_PREVIEW_SCENE;
    bool HasNativeRayInvocation = false;
    bool IsRecordReadCompute = false;
    bool HasExplicitImageLaunch = false;
    /// GpuPreviewGraphInvocation::Program; selects a per-program kernel when GpuPreviewState::ProgramComputeMask has
    /// it.
    uint32 RayProgram = 0;
    uint32 WorkItemCount = 0;
    uint64 Generation = 1;
    bool Used = false;
    bool Owned = false;
    rhi::RayGeometryHandle NativeGeometry{};
    rhi::RaySceneHandle NativeScene{};
    bool HasNativeGeometry = false;
    bool IsNativeSceneCreated = false;
    RenderGraphStorage Storage;
    rhi::BufferHandle Data{};
    /// World-feature table ranges of Data, copied from the scene record.
    GpuPreviewWorldTables WorldTables{};
    rhi::BufferHandle Texels{};
    rhi::BufferHandle Parameters{};
    rhi::BufferHandle Accumulation{};
    /// Pixels that latched each failure reason in the current camera history (LUDUS_GRAPH_FAILURE_BINDING); null
    /// when the kernel declares no failure summary. A camera commit replaces it with a zeroed buffer.
    rhi::BufferHandle Failures{};
    rhi::BufferHandle Colors{};
    rhi::BufferHandle ImageParameters{};
    rhi::TextureHandle VisibilityTexture{};
    rhi::TextureViewHandle VisibilityView{};
    rhi::TextureViewHandle VisibilityDepthView{};
    StaticArray<GpuPreviewShaderTexture, content::render_graph_format::MAX_SAMPLED_TEXTURES> SampledTextures{};
    rhi::TextureHandle StorageTexture{};
    rhi::TextureViewHandle StorageTextureView{};
    bool HasStorageTextureView = false;
    StaticArray<GpuPreviewShaderTexture, content::render_graph_format::MAX_SHADER_TEXTURES> ShaderTextures{};
    bool HasShaderOutputsOnly = false;
    uint32 ShaderTextureClearMask = 0;
    rhi::BindingSetHandle ComputeBindings{};
    rhi::BindingSetHandle ImageBindings{};
    foundation::StaticArray<GpuPreviewGraphBuffer, GPU_GRAPH_BUFFER_COUNT> GraphBuffers{};
    foundation::StaticArray<bool, GPU_GRAPH_BUFFER_COUNT> HasOwnedGraphBuffers{};
    GpuPreviewGraphBuffer RayPathCapture{}; // Caller-owned; bound only by capture-variant kernels.
    /// Caller-owned read-only storage of the kernel's external input slots; null in the slots it does not bind.
    GpuPreviewExternalInputs ExternalInputs{};
    /// Storage that a staged camera update binds, adopted when it commits.
    GpuPreviewExternalInputs PendingExternalInputs{};
    /// Slot leases, producers and publication; bound to the device for the record's lifetime, so slot
    /// generations continue across the jobs that reuse it.
    rhi::FrameProducer Output;
    GpuFrameRecord Frames[rhi::FrameProducer::SLOT_COUNT];
    GpuPreviewInfo Info;
    GpuPreviewUniform Uniform{};
    GpuPreviewCameraUpdate CameraUpdate;
    /// Next band of a tiled capture; null for whole-image dispatches.
    foundation::core::UniquePtr<GpuPreviewTiles> TilesOrNull;
    GpuDenoiser Denoiser;
    uint32 DenoisingQuality = 0;
    bool HasPendingCamera = false;
    uint32 Width = 0;
    uint32 Height = 0;
    usize DataBytes = 0;
    usize TexelBytes = 0;
    bool ComputeBindingsCreated = false;
    bool ImageBindingsCreated = false;
    rhi::RasterStatus Setup = rhi::RasterStatus::Pending;
    /// This job's own bytes; its referenced scene record charges the shared scene separately.
    usize GpuBytes = 0;
    /// Present while the reserved job waits for its ray scene; its GPU resources do not exist yet.
    foundation::core::UniquePtr<GpuPreviewCreation> CreationOrNull;
};
struct GpuPreviewState final
{
    GpuPreviewOptions Options;
    StaticArray<content::render_graph_format::StorageBuffer, content::render_graph_format::MAX_STORAGE_BUFFERS>
        StorageDescriptions{};
    // RasterBinding initializes Visibility to Both for every nested element.
    StaticArray<rhi::RasterBinding, GPU_PREVIEW_COMPUTE_BINDING_CAPACITY>
        ComputeBindings{}; // NOLINT(bugprone-invalid-enum-default-initialization)
    usize ComputeBindingCount = 0;
    uint32 WorkgroupWidth = 1;
    uint32 WorkgroupHeight = 1;
    bool HasRayPathCapture = false;
    /// The kernel reads the renderer's LTC table; LtcTable holds the uploaded copy.
    bool HasLtcTable = false;
    /// The kernel counts latched pixels by failure reason in each job's Failures buffer.
    bool HasFailureSummary = false;
    bool IsGraphRayScene = false;
    bool HasNativeRayQueries = true;
    /// Layout B is an opt-in experiment. Keep layout A for ordinary previews (#4632).
    bool ShouldPartitionNativeOpacity = false;
    bool HasVisibilityBuffer = false;
    uint32 SampledTextureCount = 0;
    rhi::TextureHandle DefaultColorInput{};
    rhi::TextureViewHandle DefaultColorInputView{};
    bool HasDefaultColorInputView = false;
    bool HasStorageTexture = false;
    rhi::TextureHandle DefaultStorageTexture{};
    rhi::TextureViewHandle DefaultStorageTextureView{};
    bool HasDefaultStorageTextureView = false;
    StaticArray<GpuPreviewShaderTexture, content::render_graph_format::MAX_SHADER_TEXTURES> DefaultShaderTextures{};
    uint32 ShaderTextureCount = 0;
    /// External input slots that every kernel of this state binds.
    uint32 ExternalInputCount = 0;
    bool HasPersistentBuffers = false;
    usize NativeRecordBytes = 0;
    uint32 Phase = 0;
    bool QuadCreated = false;
    bool IndicesCreated = false;
    bool IsLtcTableCreated = false;
    rhi::RasterStatus Setup = rhi::RasterStatus::Pending;
    rhi::RasterShaderHandle ComputeShader{};
    rhi::RasterShaderHandle NativeRayShader{};
    rhi::ComputePipelineHandle NativeRayPipeline{};
    rhi::RasterShaderHandle RecordReadComputeShader{};
    rhi::ComputePipelineHandle RecordReadComputePipeline{};
    bool HasRecordReadComputeShader = false;
    bool HasCreatedRecordReadComputePipeline = false;
    /// Per-program kernels (GpuPreviewOptions::ProgramComputeArtifacts), indexed by Pass::RayProgram.
    StaticArray<rhi::RasterShaderHandle, content::render_graph_format::MAX_RAY_PROGRAMS> ProgramComputeShaders{};
    StaticArray<rhi::ComputePipelineHandle, content::render_graph_format::MAX_RAY_PROGRAMS> ProgramComputePipelines{};
    /// Programs with their own kernel; each set bit has a created shader.
    uint32 ProgramComputeMask = 0;
    /// Programs among ProgramComputeMask whose kernel uses RecordReadLayout.
    uint32 ProgramReaderMask = 0;
    /// Programs whose compute pipeline creation was accepted.
    uint32 ProgramPipelineMask = 0;
    bool HasNativeRayShader = false;
    bool HasCreatedNativeRayPipeline = false;
    bool HasCreatedRecordReadLayout = false;
    rhi::RasterShaderHandle VertexShader{};
    rhi::RasterShaderHandle FragmentShader{};
    rhi::BindingLayoutHandle ComputeLayout{};
    rhi::BindingLayoutHandle RecordReadLayout{};
    rhi::BindingLayoutHandle ImageLayout{};
    rhi::ComputePipelineHandle ComputePipeline{};
    rhi::RasterPipelineHandle ImagePipeline{};
    rhi::BufferHandle Quad{};
    rhi::BufferHandle Indices{};
    rhi::BufferHandle LtcTable{};
    GpuPreviewRecord Jobs[GPU_PREVIEW_JOB_COUNT];
    /// At most one record per job, so a free record exists whenever a job slot does.
    StaticArray<GpuPreviewSceneRecord, GPU_PREVIEW_JOB_COUNT> Scenes{};
    usize GpuBytes = 0;
    /// One lane for the CPU preparation of large graph ray scenes, started by the first one. Declared after Jobs,
    /// so destruction drains it first: its completions then touch only the preparations, never a destroyed job.
    foundation::threading::WorkerQueue Worker;
    bool IsWorkerStarted = false;
    /// Starting the lane failed, or the build has no threads (browser): preparation stays on the caller's thread.
    bool IsWorkerUnavailable = false;
};
} // namespace ludus::graphics::renderer::internal
