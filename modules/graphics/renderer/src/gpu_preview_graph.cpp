#include "internal/gpu_preview_graph.h"
#include "internal/gpu_preview_data.h"
#include "internal/ltc_table_data.h"
#include <ludus/foundation/containers/borrowed_view.hpp>

#include <ludus/content/render_graph_format/plan.h>
#include <ludus/foundation/base/checked_integer.hpp>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/graphics/rhi/compute.h>
#include <ludus/graphics/rhi/graph.h>
#include <ludus/graphics/rhi/raster.h>

namespace ludus::graphics::renderer::internal
{
using namespace foundation;
namespace math = foundation::math;
using Status = rhi::RasterStatus;
namespace
{
// One ledger for all invocations: shared storage imports once, then each writer
// advances its version so the RHI compiler sees the actual inter-pass hazards.
constexpr usize GRAPH_SEQUENCE_RESOURCE_COUNT = rhi::DEFAULT_GRAPH_RESOURCE_COUNT;
constexpr usize JOB_BUFFER_COUNT = 8;
constexpr usize QUAD_BUFFER_INDEX = 4;
constexpr usize INDEX_BUFFER_INDEX = 5;
constexpr usize IMAGE_PARAMETERS_INDEX = 6;
constexpr usize TEXEL_BUFFER_INDEX = 7;
constexpr usize BASE_COMPUTE_USE_COUNT = 5;
constexpr usize IMAGE_USE_COUNT = 5;
constexpr usize IMAGE_VERTEX_SLICE_COUNT = 1;
constexpr usize QUAD_VERTEX_COUNT = 4;
constexpr usize QUAD_INDEX_COUNT = 6;
constexpr usize QUAD_BYTES = sizeof(math::Vector2) * QUAD_VERTEX_COUNT;
constexpr usize INDEX_BYTES = sizeof(uint16) * QUAD_INDEX_COUNT;
constexpr usize IMAGE_PARAMETERS_BYTES = LUDUS_GPU_PREVIEW_VECTOR_BYTES;
/// A native-query kernel binds at most one ray scene, declared as one acceleration-structure read.
constexpr usize RAY_SCENE_USE_COUNT = 1;
struct GpuGraphResources final
{
    struct BufferEntry final
    {
        rhi::BufferHandle Handle{};
        rhi::GraphVersion Version{};
        bool IsHistory = false;
    };
    struct TextureEntry final
    {
        rhi::TextureHandle Handle{};
        rhi::GraphVersion Version{};
        bool IsWritten = false;
        bool IsDefined = false;
    };
    struct SceneEntry final
    {
        rhi::RaySceneHandle Handle{};
        rhi::GraphVersion Version{};
    };
    StaticArray<BufferEntry, GRAPH_SEQUENCE_RESOURCE_COUNT> Buffers{};
    // All plan textures can be live in the sequence, plus fallback bindings for absent inputs.
    static constexpr usize TEXTURE_COUNT =
        content::render_graph_format::MAX_RESOURCES + content::render_graph_format::MAX_SHADER_TEXTURES + 2;
    StaticArray<TextureEntry, TEXTURE_COUNT> Textures{};
    StaticArray<SceneEntry, content::render_graph_format::MAX_RAY_PASSES> Scenes{};
    usize BufferCount = 0;
    usize TextureCount = 0;
    usize SceneCount = 0;
    /// Import a native scene once per graph; every pass that binds it declares the same version.
    Status ImportScene(rhi::DeviceHandle device,
                       rhi::OrderedGraph graph,
                       rhi::RaySceneHandle scene,
                       rhi::GraphVersion& outVersion) noexcept
    {
        for (usize index = 0; index < SceneCount; ++index)
        {
            if (Scenes[index].Handle == scene)
            {
                outVersion = Scenes[index].Version;
                return Status::Ready;
            }
        }
        if (SceneCount == Scenes.GetSize())
        {
            return Status::CapacityExceeded;
        }
        const Status status = rhi::ImportGraphRayScene(device, graph, scene, outVersion);
        if (status == Status::Ready)
        {
            Scenes[SceneCount++] = {scene, outVersion};
        }
        return status;
    }
    Status ImportBuffer(rhi::DeviceHandle device,
                        rhi::OrderedGraph graph,
                        rhi::BufferHandle buffer,
                        rhi::GraphVersion& outVersion) noexcept
    {
        for (usize index = 0; index < BufferCount; ++index)
        {
            if (Buffers[index].Handle == buffer)
            {
                outVersion = Buffers[index].Version;
                return Status::Ready;
            }
        }
        if (BufferCount == Buffers.GetSize())
        {
            return Status::CapacityExceeded;
        }
        const Status status = rhi::ImportGraphBuffer(device, graph, buffer, outVersion);
        if (status == Status::Ready)
        {
            Buffers[BufferCount++] = {buffer, outVersion};
        }
        return status;
    }
    void SetBufferVersion(rhi::BufferHandle buffer, rhi::GraphVersion version) noexcept
    {
        for (usize index = 0; index < BufferCount; ++index)
        {
            if (Buffers[index].Handle == buffer)
            {
                Buffers[index].Version = version;
                Buffers[index].IsHistory = true;
                return;
            }
        }
    }
    Status ImportTexture(rhi::DeviceHandle device,
                         rhi::OrderedGraph graph,
                         rhi::TextureHandle texture,
                         rhi::GraphVersion& outVersion,
                         bool* outIsDefinedOrNull = nullptr) noexcept
    {
        for (usize index = 0; index < TextureCount; ++index)
        {
            if (Textures[index].Handle == texture)
            {
                outVersion = Textures[index].Version;
                if (outIsDefinedOrNull != nullptr)
                {
                    *outIsDefinedOrNull = Textures[index].IsDefined;
                }
                return Status::Ready;
            }
        }
        if (TextureCount == Textures.GetSize())
        {
            return Status::CapacityExceeded;
        }
        rhi::RasterTextureState state;
        Status status = rhi::GetTextureState(device, texture, state);
        if (status == Status::Ready)
        {
            status = rhi::ImportGraphTexture(device,
                                             graph,
                                             texture,
                                             state,
                                             rhi::RasterTextureUse::SampledFragment,
                                             outVersion);
        }
        if (status == Status::Ready)
        {
            Textures[TextureCount++] = {texture, outVersion, false, state.ColorDefined};
            if (outIsDefinedOrNull != nullptr)
            {
                *outIsDefinedOrNull = state.ColorDefined;
            }
        }
        return status;
    }
    [[nodiscard]] Status AddRoots(rhi::DeviceHandle device, rhi::OrderedGraph graph) const noexcept
    {
        for (usize index = 0; index < BufferCount; ++index)
        {
            if (Buffers[index].IsHistory == true)
            {
                const Status status = rhi::AddGraphRoot(device, graph, Buffers[index].Version, rhi::GraphRoot::History);
                if (status != Status::Ready)
                {
                    return status;
                }
            }
        }
        for (usize index = 0; index < TextureCount; ++index)
        {
            if (Textures[index].IsWritten == true)
            {
                const Status status = rhi::AddGraphRoot(device, graph, Textures[index].Version, rhi::GraphRoot::Export);
                if (status != Status::Ready)
                {
                    return status;
                }
            }
        }
        return Status::Ready;
    }
    void SetTextureVersion(rhi::TextureHandle texture, rhi::GraphVersion version) noexcept
    {
        for (usize index = 0; index < TextureCount; ++index)
        {
            if (Textures[index].Handle == texture)
            {
                Textures[index].Version = version;
                Textures[index].IsWritten = true;
                Textures[index].IsDefined = true;
                return;
            }
        }
    }
};
// Record the raster producers once; every ray pass of the graph samples the version they write.
// A base producer clears the pair, and the producer then loads that version to add its own items.
Status AppendVisibilityProducer(rhi::DeviceHandle device,
                                const GpuPreviewRecord& job,
                                rhi::OrderedGraph graph,
                                const VisibilityRasterPass& visibility,
                                rhi::GraphVersion& outWritten) noexcept
{
    const bool hasBase = visibility.BaseProducerOrNull != nullptr;
    const rhi::RasterLoad expected = hasBase == true ? rhi::RasterLoad::Load : rhi::RasterLoad::Clear;
    if (visibility.Attachment.ColorLoad != expected || visibility.Attachment.DepthLoad != expected)
    {
        return Status::InvalidDescription;
    }
    rhi::RasterTextureState visibilityState;
    rhi::GraphVersion previous;
    Status status = rhi::GetTextureState(device, job.VisibilityTexture, visibilityState);
    if (status == Status::Ready)
    {
        status = rhi::ImportGraphTexture(device,
                                         graph,
                                         job.VisibilityTexture,
                                         visibilityState,
                                         rhi::RasterTextureUse::SampledCompute,
                                         previous);
    }
    if (status == Status::Ready && hasBase == true)
    {
        rhi::RasterPassDescription base = visibility.Attachment;
        base.ColorLoad = rhi::RasterLoad::Clear;
        base.DepthLoad = rhi::RasterLoad::Clear;
        rhi::GraphVersion cleared;
        status =
            visibility.BaseProducerOrNull->AppendVisibilityView(visibility.BaseView, graph, base, previous, cleared);
        previous = cleared;
    }
    if (status == Status::Ready)
    {
        status = visibility.ProducerOrNull->AppendVisibilityView(visibility.View,
                                                                 graph,
                                                                 visibility.Attachment,
                                                                 previous,
                                                                 outWritten);
    }
    return status;
}
// A clear-only attachment pass defines the version that the storage dispatch reads and updates.
Status AppendShaderTextureClear(rhi::DeviceHandle device,
                                rhi::OrderedGraph graph,
                                rhi::TextureHandle texture,
                                rhi::GraphVersion& inoutVersion) noexcept
{
    rhi::GraphVersion cleared;
    const Status reserved = rhi::NextGraphVersion(device, graph, inoutVersion, cleared);
    if (reserved != Status::Ready)
    {
        return reserved;
    }
    const rhi::GraphUse use{cleared, rhi::GraphAccessMode::ColorWrite};
    rhi::GraphPassDescription clear;
    clear.Name = "Clear shader texture";
    clear.Attachment.Color = texture;
    for (float32& channel : clear.Attachment.Clear)
    {
        channel = 0;
    }
    clear.Attachment.DepthLoad = rhi::RasterLoad::Discard;
    clear.Uses = &use;
    clear.UseCount = 1;
    const Status added = rhi::AddGraphPass(device, graph, clear);
    if (added == Status::Ready)
    {
        inoutVersion = cleared;
    }
    return added;
}

Status AppendGpuGraph(rhi::DeviceHandle device,
                      const GpuPreviewState& state,
                      const GpuPreviewRecord& job,
                      uint32 image,
                      rhi::OrderedGraph graph,
                      GpuGraphResources& inoutResources,
                      const rhi::TextureHandle* targetOrNull = nullptr,
                      const rhi::GraphVersion* visibilityVersionOrNull = nullptr) noexcept
{
    constexpr usize COLOR_BUFFER_INDEX = 3;
    const bool isBufferDispatch = job.WorkItemCount != 0;
    const bool isStorageDispatch = rhi::IsNull(job.StorageTexture) == false;
    const bool hasImage = isBufferDispatch == false && isStorageDispatch == false && job.HasShaderOutputsOnly == false;
    Status status = Status::Ready;
    // A tiled job reads the uniform copy whose Tile selects its prepared band, through that copy's bindings.
    const GpuPreviewTiles* tilesOrNull = job.TilesOrNull.Get();
    const rhi::BufferHandle parameters = tilesOrNull != nullptr ? tilesOrNull->Parameters : job.Parameters;
    const StaticArray<rhi::BufferHandle, JOB_BUFFER_COUNT> buffers{{job.Data,
                                                                    parameters,
                                                                    job.Accumulation,
                                                                    job.Colors,
                                                                    state.Quad,
                                                                    state.Indices,
                                                                    job.ImageParameters,
                                                                    job.Texels}};
    StaticArray<rhi::GraphVersion, JOB_BUFFER_COUNT> versions{};
    for (usize i = 0; i < JOB_BUFFER_COUNT; ++i)
    {
        if (hasImage == false && i >= QUAD_BUFFER_INDEX && i <= IMAGE_PARAMETERS_INDEX)
        {
            continue;
        }
        status = inoutResources.ImportBuffer(device, graph, buffers[i], versions[i]);
        if (status != Status::Ready)
        {
            return status;
        }
    }
    const rhi::TextureHandle target = targetOrNull != nullptr ? *targetOrNull : job.Frames[image].Texture;
    rhi::GraphVersion texture;
    rhi::GraphVersion output;
    rhi::GraphVersion accumulation;
    rhi::GraphVersion colors;
    if (hasImage == true)
    {
        status = inoutResources.ImportTexture(device, graph, target, texture);
        if (status == Status::Ready)
        {
            status = rhi::NextGraphVersion(device, graph, texture, output);
        }
    }
    if (status == Status::Ready)
    {
        status = rhi::NextGraphVersion(device, graph, versions[2], accumulation);
    }
    if (status == Status::Ready)
    {
        status = rhi::NextGraphVersion(device, graph, versions[COLOR_BUFFER_INDEX], colors);
    }
    if (status != Status::Ready)
    {
        return status;
    }
    const usize pixels = usize(job.Width) * job.Height;
    // GraphUse::Visibility defaults to RasterVisibility::Both; LLVM 23 overlooks that
    // member initializer for the value-initialized tail of this array (.clang-tidy).
    // NOLINTBEGIN(bugprone-invalid-enum-default-initialization)
    // Beyond the frozen ABI's bindings: a capture-variant kernel's ray path buffer, the LTC table and the failure
    // summary.
    StaticArray<rhi::GraphUse,
                LUDUS_GRAPH_COMPUTE_BINDING_COUNT + 1 + LUDUS_GRAPH_LTC_TABLE_BINDING_COUNT +
                    LUDUS_GRAPH_FAILURE_BINDING_COUNT + RAY_SCENE_USE_COUNT +
                    content::render_graph_format::MAX_SHADER_TEXTURES +
                    content::render_graph_format::MAX_SAMPLED_TEXTURES +
                    content::render_graph_format::MAX_PASS_EXTERNAL_INPUTS + 1>
        computeUses{{{versions[0], rhi::GraphAccessMode::StorageRead, 0, job.DataBytes, rhi::RasterVisibility::Compute},
                     {versions[1],
                      rhi::GraphAccessMode::Uniform,
                      0,
                      sizeof(internal::GpuPreviewUniform),
                      rhi::RasterVisibility::Compute},
                     {accumulation,
                      rhi::GraphAccessMode::StorageReadWrite,
                      0,
                      pixels * LUDUS_GPU_PREVIEW_ACCUMULATION_BYTES,
                      rhi::RasterVisibility::Compute},
                     {colors,
                      rhi::GraphAccessMode::StorageReadWrite,
                      0,
                      pixels * LUDUS_GPU_PREVIEW_VECTOR_BYTES,
                      rhi::RasterVisibility::Compute},
                     {versions[TEXEL_BUFFER_INDEX],
                      rhi::GraphAccessMode::StorageRead,
                      0,
                      job.TexelBytes,
                      rhi::RasterVisibility::Compute}}};
    // NOLINTEND(bugprone-invalid-enum-default-initialization)
    usize computeUseCount = BASE_COMPUTE_USE_COUNT;
    for (usize slot = 0; state.HasPersistentBuffers == true && slot < GPU_GRAPH_BUFFER_COUNT; ++slot)
    {
        const GpuPreviewGraphBuffer& buffer = job.GraphBuffers[slot];
        rhi::GraphVersion previous;
        status = inoutResources.ImportBuffer(device, graph, buffer.Buffer, previous);
        if (status != Status::Ready)
        {
            return status;
        }
        const bool isRecordReader = (job.IsRecordReadCompute == true || job.HasNativeRayInvocation == true) &&
                                    state.NativeRecordBytes != 0 &&
                                    slot + LUDUS_GRAPH_BUFFER0_BINDING == LUDUS_GRAPH_BUFFER1_BINDING;
        rhi::GraphVersion bound;
        if (isRecordReader == true)
        {
            bound = previous;
        }
        else
        {
            status = rhi::NextGraphVersion(device, graph, previous, bound);
            if (status != Status::Ready)
            {
                return status;
            }
            inoutResources.SetBufferVersion(buffer.Buffer, bound);
        }
        computeUses[computeUseCount++] = {bound,
                                          isRecordReader == true ? rhi::GraphAccessMode::StorageRead
                                                                 : rhi::GraphAccessMode::StorageReadWrite,
                                          0,
                                          buffer.Size,
                                          rhi::RasterVisibility::Compute};
    }
    // Host publications are only read, so every pass of the sequence uses the imported version.
    for (uint32 slot = 0; slot < state.ExternalInputCount; ++slot)
    {
        const GpuPreviewGraphBuffer& input = job.ExternalInputs[slot];
        bool isAlreadyRead = false;
        for (uint32 earlier = 0; earlier < slot; ++earlier)
        {
            isAlreadyRead = isAlreadyRead == true || job.ExternalInputs[earlier].Buffer == input.Buffer;
        }
        if (isAlreadyRead == true)
        {
            continue;
        }
        rhi::GraphVersion published;
        status = inoutResources.ImportBuffer(device, graph, input.Buffer, published);
        if (status != Status::Ready)
        {
            return status;
        }
        computeUses[computeUseCount++] = {published,
                                          rhi::GraphAccessMode::StorageRead,
                                          0,
                                          input.Size,
                                          rhi::RasterVisibility::Compute};
    }
    status = job.Storage.AppendUses(graph,
                                    {computeUses.GetData() + computeUseCount, computeUses.GetSize() - computeUseCount});
    if (status != Status::Ready)
    {
        return status;
    }
    computeUseCount += job.Storage.GetCount();
    if (visibilityVersionOrNull != nullptr)
    {
        computeUses[computeUseCount++] = {*visibilityVersionOrNull,
                                          rhi::GraphAccessMode::Sampled,
                                          0,
                                          0,
                                          rhi::RasterVisibility::Compute};
    }
    for (uint32 slot = 0; slot < state.SampledTextureCount; ++slot)
    {
        const rhi::TextureHandle sampledTexture = job.SampledTextures[slot].Texture;
        const rhi::TextureHandle colorInput =
            rhi::IsNull(sampledTexture) == true ? state.DefaultColorInput : sampledTexture;
        bool isAlreadySampled = false;
        for (uint32 earlier = 0; earlier < slot; ++earlier)
        {
            isAlreadySampled = isAlreadySampled == true || job.SampledTextures[earlier].Texture == sampledTexture;
        }
        if (isAlreadySampled == true)
        {
            continue;
        }
        rhi::GraphVersion sampled;
        status = inoutResources.ImportTexture(device, graph, colorInput, sampled);
        if (status != Status::Ready)
        {
            return status;
        }
        computeUses[computeUseCount++] = {sampled, rhi::GraphAccessMode::Sampled, 0, 0, rhi::RasterVisibility::Compute};
    }
    const auto appendStorageTexture = [&](rhi::TextureHandle storageTexture, bool shouldClear) noexcept {
        rhi::GraphVersion previous;
        rhi::GraphVersion next;
        bool isDefined = false;
        Status result = inoutResources.ImportTexture(device, graph, storageTexture, previous, &isDefined);
        // A clear-capable allocation starts undefined after allocation or resize. Initialize it
        // to zero even when an earlier pass uses Load, matching uploaded storage textures.
        if (result == Status::Ready && (shouldClear == true || isDefined == false))
        {
            result = AppendShaderTextureClear(device, graph, storageTexture, previous);
        }
        if (result == Status::Ready)
        {
            result = rhi::NextGraphVersion(device, graph, previous, next);
        }
        if (result == Status::Ready)
        {
            computeUses[computeUseCount++] = {next,
                                              rhi::GraphAccessMode::StorageTextureWrite,
                                              0,
                                              0,
                                              rhi::RasterVisibility::Compute};
            inoutResources.SetTextureVersion(storageTexture, next);
        }
        return result;
    };
    if (state.HasStorageTexture == true)
    {
        status =
            appendStorageTexture(isStorageDispatch == true ? job.StorageTexture : state.DefaultStorageTexture, false);
    }
    for (uint32 slot = 0; slot < state.ShaderTextureCount && status == Status::Ready; ++slot)
    {
        const rhi::TextureHandle shaderTexture = job.ShaderTextures[slot].Texture;
        status = appendStorageTexture(rhi::IsNull(shaderTexture) == true ? state.DefaultShaderTextures[slot].Texture
                                                                         : shaderTexture,
                                      (job.ShaderTextureClearMask & (uint32{1} << slot)) != 0);
    }
    if (status != Status::Ready)
    {
        return status;
    }
    if (state.HasRayPathCapture == true)
    {
        // Every pass appends to the one shared capture buffer, so each pass writes a new version.
        rhi::GraphVersion previous;
        rhi::GraphVersion next;
        status = inoutResources.ImportBuffer(device, graph, job.RayPathCapture.Buffer, previous);
        if (status == Status::Ready)
        {
            status = rhi::NextGraphVersion(device, graph, previous, next);
        }
        if (status != Status::Ready)
        {
            return status;
        }
        inoutResources.SetBufferVersion(job.RayPathCapture.Buffer, next);
        computeUses[computeUseCount++] = {next,
                                          rhi::GraphAccessMode::StorageReadWrite,
                                          0,
                                          job.RayPathCapture.Size,
                                          rhi::RasterVisibility::Compute};
    }
    // R17a: a native-query kernel reads its bound scene through a declared acceleration-structure use.
    for (usize index = 0; index < state.ComputeBindingCount; ++index)
    {
        if (state.ComputeBindings[index].Kind != rhi::RasterBindingKind::RayScene)
        {
            continue;
        }
        rhi::GraphVersion scene;
        status = inoutResources.ImportScene(device, graph, job.NativeScene, scene);
        if (status != Status::Ready)
        {
            return status;
        }
        computeUses[computeUseCount++] = {scene,
                                          rhi::GraphAccessMode::AccelerationStructureRead,
                                          0,
                                          0,
                                          rhi::RasterVisibility::Compute};
    }
    if (state.HasLtcTable == true)
    {
        // Uploaded once at setup and only read afterwards, so every pass reads its imported version.
        rhi::GraphVersion table;
        status = inoutResources.ImportBuffer(device, graph, state.LtcTable, table);
        if (status != Status::Ready)
        {
            return status;
        }
        computeUses[computeUseCount++] = {table,
                                          rhi::GraphAccessMode::StorageRead,
                                          0,
                                          sizeof(LTC_TABLE),
                                          rhi::RasterVisibility::Compute};
    }
    GpuPreviewUniform region{};
    region.Dimensions[0] = job.Width;
    region.Dimensions[1] = job.Height;
    SetGpuPreviewTile(region, tilesOrNull != nullptr ? tilesOrNull->Region : GpuPreviewTileRegion{});
    // An empty band, when the grid is finer than the image, still dispatches one group whose threads all return.
    const uint32 columns = region.Tile[GPU_PREVIEW_TILE_END_X] - region.Tile[GPU_PREVIEW_TILE_ORIGIN_X];
    const uint32 rows = region.Tile[GPU_PREVIEW_TILE_END_Y] - region.Tile[GPU_PREVIEW_TILE_ORIGIN_Y];
    if (state.HasFailureSummary == true)
    {
        // Each pass adds the pixels that latch a failure, so every pass writes a new version.
        rhi::GraphVersion previous;
        rhi::GraphVersion next;
        status = inoutResources.ImportBuffer(device, graph, job.Failures, previous);
        if (status == Status::Ready)
        {
            status = rhi::NextGraphVersion(device, graph, previous, next);
        }
        if (status != Status::Ready)
        {
            return status;
        }
        inoutResources.SetBufferVersion(job.Failures, next);
        computeUses[computeUseCount++] = {next,
                                          rhi::GraphAccessMode::StorageReadWrite,
                                          0,
                                          GRAPH_FAILURE_BYTES,
                                          rhi::RasterVisibility::Compute};
    }
    const uint32 dispatchWidth = isBufferDispatch == true ? GetSceneWorkRowWidth(job.WorkItemCount) : columns;
    const uint32 dispatchRows = isBufferDispatch == true ? GetSceneWorkRowCount(job.WorkItemCount) : rows;
    const bool hasProgramKernel = job.HasNativeRayInvocation == false &&
                                  job.RayProgram < content::render_graph_format::MAX_RAY_PROGRAMS &&
                                  (state.ProgramComputeMask & (uint32{1} << job.RayProgram)) != 0;
    const rhi::ComputePipelineHandle pipeline = hasProgramKernel == true ? state.ProgramComputePipelines[job.RayProgram]
                                                : job.IsRecordReadCompute == true    ? state.RecordReadComputePipeline
                                                : job.HasNativeRayInvocation == true ? state.NativeRayPipeline
                                                                                     : state.ComputePipeline;
    const rhi::ComputeDispatch dispatch{pipeline,
                                        tilesOrNull != nullptr ? tilesOrNull->Bindings : job.ComputeBindings,
                                        {dispatchWidth == 0 ? 1 : (dispatchWidth - 1) / state.WorkgroupWidth + 1,
                                         dispatchRows == 0 ? 1 : (dispatchRows - 1) / state.WorkgroupHeight + 1,
                                         1}};
    rhi::GraphPassDescription compute;
    compute.Name = isStorageDispatch == true            ? "Scene storage texture dispatch"
                   : isBufferDispatch == true           ? "Scene buffer dispatch"
                   : job.HasNativeRayInvocation == true ? "Native Metal ray stages"
                                                        : "GPU preview transport";
    compute.Uses = computeUses.GetData();
    compute.UseCount = computeUseCount;
    compute.Dispatch = &dispatch;
    status = rhi::AddGraphPass(device, graph, compute);
    if (status != Status::Ready || hasImage == false)
    {
        return status;
    }
    if (job.DenoisingQuality != 0)
    {
        rhi::GraphVersion denoised;
        status = rhi::NextGraphVersion(device, graph, colors, denoised);
        if (status != Status::Ready)
        {
            return status;
        }
        const rhi::GraphUse use{denoised,
                                rhi::GraphAccessMode::StorageReadWrite,
                                0,
                                pixels * LUDUS_GPU_PREVIEW_VECTOR_BYTES,
                                rhi::RasterVisibility::Compute};
        const rhi::ComputeDispatch denoising = job.Denoiser.GetDispatch();
        rhi::GraphPassDescription pass;
        pass.Name = "OIDN HDR denoising";
        pass.Uses = &use;
        pass.UseCount = 1;
        pass.Dispatch = &denoising;
        status = rhi::AddGraphPass(device, graph, pass);
        if (status != Status::Ready)
        {
            return status;
        }
        colors = denoised;
    }
    const StaticArray<rhi::RasterVertexSlice, IMAGE_VERTEX_SLICE_COUNT> slices{{{state.Quad, 0, QUAD_BYTES}}};
    const rhi::RasterDraw draw{state.ImagePipeline,
                               job.ImageBindings,
                               {slices.GetData(), slices.GetSize()},
                               state.Indices,
                               0,
                               QUAD_INDEX_COUNT,
                               QUAD_VERTEX_COUNT,
                               1};
    const StaticArray<rhi::GraphUse, IMAGE_USE_COUNT> imageUses{
        {{versions[QUAD_BUFFER_INDEX], rhi::GraphAccessMode::Vertex, 0, QUAD_BYTES},
         {colors,
          rhi::GraphAccessMode::StorageRead,
          0,
          pixels * LUDUS_GPU_PREVIEW_VECTOR_BYTES,
          rhi::RasterVisibility::Fragment},
         {versions[INDEX_BUFFER_INDEX], rhi::GraphAccessMode::Index, 0, INDEX_BYTES},
         {versions[IMAGE_PARAMETERS_INDEX],
          rhi::GraphAccessMode::Uniform,
          0,
          IMAGE_PARAMETERS_BYTES,
          rhi::RasterVisibility::Fragment},
         {output, rhi::GraphAccessMode::ColorWrite}}};
    rhi::GraphPassDescription present;
    present.Name = "GPU preview image";
    present.Attachment.Color = target;
    if (targetOrNull != nullptr)
    {
        present.Attachment.DepthStore = rhi::RasterStore::Discard;
        // The full attachment clears, then the resolve reads only pixels present in the launch buffer.
        present.Attachment.UseScissor = job.HasExplicitImageLaunch;
        present.Attachment.Scissor = {0, 0, job.Width, job.Height};
    }
    present.Uses = imageUses.GetData();
    present.UseCount = imageUses.GetSize();
    present.Draws = &draw;
    present.DrawCount = 1;
    status = rhi::AddGraphPass(device, graph, present);
    if (status == Status::Ready)
    {
        status = rhi::AddGraphRoot(device, graph, accumulation, rhi::GraphRoot::History);
    }
    inoutResources.SetTextureVersion(target, output);
    return status;
}
} // namespace
Status CreateGpuGraphStorageTexture(rhi::DeviceHandle device,
                                    GraphStorageTextureSize size,
                                    rhi::TextureHandle& outTexture) noexcept
{
    rhi::RasterCapabilities capabilities;
    const Status ready = rhi::GetRasterCapabilities(device, capabilities);
    if (ready != Status::Ready)
    {
        return ready;
    }
    const usize rowBytes = usize(size.Width) * LUDUS_GRAPH_TEXTURE_CHANNELS;
    usize bytes = 0;
    if (foundation::TryMultiply(rowBytes, usize(size.Height), bytes) == false ||
        bytes > capabilities.MaxTextureUploadBytes)
    {
        return Status::CapacityExceeded;
    }
    Array<uint8> zeros;
    if (zeros.TryResize(bytes) == false)
    {
        return Status::OutOfMemory;
    }
    rhi::TextureDescription description;
    description.Width = size.Width;
    description.Height = size.Height;
    description.IsStorage = true;
    description.AsyncUpload = true;
    return rhi::CreateTexture(device, description, {{zeros.GetData(), bytes}, rowBytes}, outTexture);
}

Status BuildGpuGraphSequence(rhi::DeviceHandle device,
                             const GpuPreviewState& state,
                             BorrowedView<const GpuPreviewRecord*> jobs,
                             BorrowedView<const rhi::TextureHandle> targets,
                             rhi::OrderedGraph& outGraph,
                             const VisibilityRasterPass* visibilityOrNull,
                             const rhi::ComputeWorkload* prefixOrNull) noexcept
{
    GpuGraphResources resources;
    Array<rhi::GraphVersion> versions;
    if (prefixOrNull != nullptr && (prefixOrNull->GetBufferCount() > resources.Buffers.GetSize() ||
                                    versions.TryResize(prefixOrNull->GetBufferCount()) == false))
    {
        return prefixOrNull->GetBufferCount() > resources.Buffers.GetSize() ? Status::CapacityExceeded
                                                                            : Status::OutOfMemory;
    }
    Status status = prefixOrNull == nullptr
                        ? rhi::CreateOrderedGraph(device, outGraph)
                        : prefixOrNull->BuildGraph(outGraph, {versions.GetData(), versions.GetSize()}, false);
    for (usize i = 0; status == Status::Ready && i < versions.GetSize(); ++i)
    {
        rhi::BufferHandle buffer;
        status = prefixOrNull->GetBuffer(i, buffer);
        if (status == Status::Ready)
        {
            resources.Buffers[resources.BufferCount++] = {buffer, versions[i], true};
        }
    }
    if (status != Status::Ready)
    {
        return status;
    }
    rhi::GraphVersion visibility;
    if (visibilityOrNull != nullptr)
    {
        status = AppendVisibilityProducer(device, *jobs[0], outGraph, *visibilityOrNull, visibility);
    }
    for (usize index = 0; status == Status::Ready && index < jobs.GetSize(); ++index)
    {
        status = AppendGpuGraph(device,
                                state,
                                *jobs[index],
                                0,
                                outGraph,
                                resources,
                                &targets[index],
                                visibilityOrNull != nullptr ? &visibility : nullptr);
    }
    if (status == Status::Ready)
    {
        status = resources.AddRoots(device, outGraph);
    }
    rhi::GraphReport report;
    if (status == Status::Ready)
    {
        status = rhi::CompileOrderedGraph(device, outGraph, report);
    }
    if (status != Status::Ready)
    {
        static_cast<void>(rhi::DiscardOrderedGraph(device, outGraph));
    }
    return status;
}
Status BuildGpuGraph(rhi::DeviceHandle device,
                     const GpuPreviewState& state,
                     const GpuPreviewRecord& job,
                     uint32 image,
                     rhi::OrderedGraph& outGraph,
                     const rhi::TextureHandle* targetOrNull,
                     const VisibilityRasterPass* visibilityOrNull) noexcept
{
    Status status = targetOrNull == nullptr ? rhi::CreateOrderedGraph(device, outGraph) : Status::Ready;
    rhi::GraphVersion visibility;
    if (status == Status::Ready && visibilityOrNull != nullptr)
    {
        status = AppendVisibilityProducer(device, job, outGraph, *visibilityOrNull, visibility);
    }
    GpuGraphResources resources;
    if (status == Status::Ready)
    {
        status = AppendGpuGraph(device,
                                state,
                                job,
                                image,
                                outGraph,
                                resources,
                                targetOrNull,
                                visibilityOrNull != nullptr ? &visibility : nullptr);
    }
    if (status == Status::Ready)
    {
        status = resources.AddRoots(device, outGraph);
    }
    rhi::GraphReport report;
    if (status == Status::Ready)
    {
        status = rhi::CompileOrderedGraph(device, outGraph, report);
    }
    return status;
}
} // namespace ludus::graphics::renderer::internal
