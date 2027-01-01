#include "reference_raster.h"
#include "internal/backend.h"
#include "internal/lifecycle.h"
#include "internal/native_interop.h"
#include "internal/owner.h"
#include "internal/profile.h"
#include "internal/queue_domains.h"
#include "internal/spatial_upscale_backend.h"
#include <cstring>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/graphics/rhi/lifetime.h>
namespace ludus::graphics::rhi::reference
{
namespace
{
struct UploadStaging final
{
    foundation::Array<foundation::uint8> Bytes;
    foundation::usize CopyBytes = 0;
    foundation::usize Destination = 0;
};
foundation::StaticArray<UploadStaging, internal::LIFETIME_TRANSFERS> gUploadStaging;
} // namespace
void Reset() noexcept
{
    NativeAvailable = true;
    NativePending = NativeLost = false;
    NativePublishResult = RasterStatus::Ready;
    NativePublications = NativeReleases = NativeRetirements = 0;
    ProfileAvailable = true;
    HdrAvailable = true;
    HasLineFill = true;
    ComputeAvailable = true;
    HasRasterStorageOverride = false;
    RasterStorageOverride = {};
    HasIndirectOverride = false;
    IndirectOverride = {};
    LastTextureUse = RasterTextureUse::Undefined;
    IsSpatialUpscaleAvailable = false;
    SpatialUpscaleEncodes = 0;
    FormatBlendUnavailable = false;
    OverrideRasterLimits = false;
    HasBindingLimitOverride = false;
    for (bool& unavailable : FormatUnavailable)
    {
        unavailable = false;
    }
    IsRayAvailable = false;
    RayBuildResult = RayBuildPoll = RasterStatus::Pending;
    RayResidentBytes = RayScratchBytes = 0;
    RayGeometryUpdates = 0;
    RaySceneUpdates = 0;
    RayCompactions = 0;
    RayCompactedBytes = 0;
    Dispatches = 0;
    IsAsyncQueueAvailable = false;
    QueueBeginResult = RasterStatus::Ready;
    QueueEventCount = 0;
    SelectedQueue = GraphQueue::Direct;
    IsQueueProgramActive = false;
    QueueValues = {};
    ComputeResult = RasterStatus::Ready;
    Next = RasterStatus::Ready;
    Submission = RasterStatus::Ready;
    LastRequest = 0;
    PendingCount = 0;
    LossOnCompletion = 0;
    Submitted = 0;
    Completed = 0;
    OwnerLimit = 1;
    Owners = {};
    CompletionPolls = 0;
    ShouldCompleteAfterPoll = false;
    Draws = Passes = Barriers = 0;
    PassStart = PassPrepare = RasterStatus::Ready;
    DrawResult = RasterStatus::Ready;
    Discards = 0;
    Copies = 0;
    BufferWriteStatus = RasterStatus::Ready;
    BufferWrites = 0;
    BufferWriteBytes = 0;
    AnnotationCount = 0;
    OpenPassLabels = 0;
    PassLabelsOpenAtPassEnd = 0;
    TransferStart = ReadbackCopy = RasterStatus::Ready;
    RetainTransfersOnReset = false;
    for (auto& direction : TransferOccupied)
    {
        for (auto& occupied : direction)
        {
            occupied = false;
        }
    }
    for (auto& direction : Transfers)
    {
        for (auto& status : direction)
        {
            status = RasterStatus::Pending;
        }
    }
    for (auto& pipeline : Pipelines)
    {
        pipeline = {};
    }
    for (auto& size : BufferSizes)
    {
        size = 0;
    }
    for (auto& count : Creates)
    {
        count = 0;
    }
    for (auto& count : Destroys)
    {
        count = 0;
    }
}
} // namespace ludus::graphics::rhi::reference
namespace ludus::graphics::rhi::backend
{
using namespace foundation;
namespace
{
RasterStatus Created(internal::RasterKind kind, uint32 request) noexcept
{
    ++reference::Creates[static_cast<usize>(kind)];
    reference::LastRequest = request;
    if (reference::Next == RasterStatus::Pending)
    {
        if (reference::PendingRequests.TryResize(reference::PendingCount + 1))
        {
            reference::PendingRequests[reference::PendingCount++] = request;
        }
        internal::RasterExpect(request, internal::RasterCallbacks::One);
    }
    return reference::Next;
}
} // namespace
RasterStatus RasterGrow(internal::RasterKind kind, usize count) noexcept
{
    if (kind == internal::RasterKind::Buffer)
    {
        return reference::BufferBytes.EnsureSlots(count) && reference::BufferSizes.EnsureSlots(count)
                   ? RasterStatus::Ready
                   : internal::StorageFailure();
    }
    if (kind == internal::RasterKind::Texture)
    {
        return reference::TextureBytes.EnsureSlots(count) && reference::TextureDescriptions.EnsureSlots(count)
                   ? RasterStatus::Ready
                   : internal::StorageFailure();
    }
    if (kind == internal::RasterKind::Pipeline)
    {
        return reference::Pipelines.EnsureSlots(count) ? RasterStatus::Ready : internal::StorageFailure();
    }
    return RasterStatus::Ready;
}
RasterStatus RasterPrepareStorage() noexcept
{
    return RasterStatus::Ready;
}
ComputeCapabilities ComputeLimits() noexcept
{
    return reference::ProfileAvailable && reference::ComputeAvailable && Kind() != Backend::WebGL2
               ? ComputeCapabilities{134217728, 256, {256, 256, 64}, 256, {65535, 65535, 65535}, 8}
               : ComputeCapabilities{};
}
RasterStatus ComputeCreatePipeline(usize, const internal::ComputePipelineInfo&, uint32 request) noexcept
{
    return Created(internal::RasterKind::ComputePipeline, request);
}
namespace
{
void RecordQueueEvent(reference::QueueEventKind kind, GraphQueue queue, uint32 pass, uint64 value) noexcept
{
    if (reference::QueueEventCount < reference::QUEUE_JOURNAL_CAPACITY)
    {
        reference::QueueEvents[reference::QueueEventCount++] = {kind, queue, pass, value};
    }
}
usize GetQueueSlot(GraphQueue queue) noexcept
{
    return static_cast<usize>(queue);
}
} // namespace
QueueCapabilities QueueLimits() noexcept
{
    QueueCapabilities result;
    result.Direct = { .IsCreated = true, .HasGraphics = true, .HasCompute = true, .HasTransfer = true };
    if (reference::IsAsyncQueueAvailable == true && internal::IsAsyncComputeQueueRequested() == true)
    {
        result.AsyncComputeTopology = QueueTopology::SeparateQueue;
        result.AsyncCompute = { .IsCreated = true, .HasGraphics = false, .HasCompute = true, .HasTransfer = true };
    }
    return result;
}
RasterStatus QueuePrepareGraph() noexcept
{
    return reference::IsAsyncQueueAvailable == true ? RasterStatus::Ready : RasterStatus::Unsupported;
}
RasterStatus QueueBeginGraph() noexcept
{
    if (reference::QueueBeginResult != RasterStatus::Ready)
    {
        return reference::QueueBeginResult;
    }
    if (reference::IsQueueProgramActive == true)
    {
        return RasterStatus::InvalidState;
    }
    reference::IsQueueProgramActive = true;
    reference::SelectedQueue = GraphQueue::Direct;
    const uint64 start = ++reference::QueueValues[GetQueueSlot(GraphQueue::Direct)];
    RecordQueueEvent(reference::QueueEventKind::Begin, GraphQueue::Direct, GRAPH_EXTERNAL_INDEX, start);
    return RasterStatus::Ready;
}
RasterStatus QueueSelect(GraphQueue queue) noexcept
{
    if (reference::IsQueueProgramActive == false)
    {
        return RasterStatus::InvalidState;
    }
    reference::SelectedQueue = queue;
    return RasterStatus::Ready;
}
RasterStatus QueueSignal(uint32 afterPass, uint64& outValue) noexcept
{
    if (reference::IsQueueProgramActive == false)
    {
        return RasterStatus::InvalidState;
    }
    outValue = ++reference::QueueValues[GetQueueSlot(reference::SelectedQueue)];
    RecordQueueEvent(reference::QueueEventKind::Signal, reference::SelectedQueue, afterPass, outValue);
    return RasterStatus::Ready;
}
RasterStatus QueueWait(GraphQueue signalQueue, uint64 value, uint32 beforePass) noexcept
{
    if (reference::IsQueueProgramActive == false || signalQueue == reference::SelectedQueue || value == 0 ||
        value > reference::QueueValues[GetQueueSlot(signalQueue)])
    {
        return RasterStatus::InvalidState;
    }
    RecordQueueEvent(reference::QueueEventKind::Wait, reference::SelectedQueue, beforePass, value);
    return RasterStatus::Ready;
}
RasterStatus QueueEndGraph() noexcept
{
    if (reference::IsQueueProgramActive == false)
    {
        return RasterStatus::Ready;
    }
    reference::IsQueueProgramActive = false;
    reference::SelectedQueue = GraphQueue::Direct;
    const uint64 join = ++reference::QueueValues[GetQueueSlot(GraphQueue::AsyncCompute)];
    RecordQueueEvent(reference::QueueEventKind::End, GraphQueue::Direct, GRAPH_EXTERNAL_INDEX, join);
    return RasterStatus::Ready;
}
RasterStatus ComputeEncode(const internal::ComputePacket& packet) noexcept
{
    reference::DispatchPacket = packet;
    ++reference::Dispatches;
    if (reference::IsQueueProgramActive == true)
    {
        RecordQueueEvent(reference::QueueEventKind::Dispatch, reference::SelectedQueue, GRAPH_EXTERNAL_INDEX, 0);
    }
    return reference::ComputeResult;
}
void ComputeBufferBarrier(usize, GraphAccessMode) noexcept {}
RasterStorageCapabilities RasterStorageLimits() noexcept
{
    if (reference::HasRasterStorageOverride == true)
    {
        return reference::RasterStorageOverride;
    }
    constexpr uint32 STORAGE_BUFFERS = 8;
    constexpr uint32 STORAGE_TEXTURES = 4;
    return ComputeLimits().MaxStorageRange == 0
               ? RasterStorageCapabilities{}
               : RasterStorageCapabilities{STORAGE_BUFFERS, STORAGE_BUFFERS, true, STORAGE_TEXTURES, STORAGE_TEXTURES};
}
IndirectCapabilities IndirectLimits() noexcept
{
    if (reference::HasIndirectOverride == true)
    {
        return reference::IndirectOverride;
    }
    if (ComputeLimits().MaxStorageRange == 0)
    {
        return {};
    }
    return
    {
        .ArgumentAlignment = internal::INDIRECT_ARGUMENT_ALIGNMENT_BYTES,
        .MaxCommandsPerDraw = internal::MAX_INDIRECT_COMMANDS_PER_DRAW,
        .HasNonIndexedDraws = true,
        .HasDrawOffsets = true,
        .HasFirstInstance = true,
        .HasIndirectDispatch = true,
    };
}
FormatCapabilities FormatLimits(RasterFormat format) noexcept
{
    if (static_cast<uint8>(format) > static_cast<uint8>(RasterFormat::Bc5RgUnorm) ||
        reference::FormatUnavailable[static_cast<usize>(format)] == true)
    {
        return {};
    }
    FormatCapabilities result = internal::PortableFormatLimits(format, RasterLimits());
    result.HasUnalignedBlockExtents =
        internal::CompressedTexture(format) == true && (Kind() == Backend::Vulkan || Kind() == Backend::Metal);
    result.MaxArrayLayers = 2048;
    result.MaxCubeDimension = result.MaxSampledDimension2D;
    result.MaxDimension3D = internal::CompressedTexture(format) ? 0U : 2048U;
    result.PartialViews = result.Uses.Sampled;
    result.AttachmentViews = result.DepthSampled = result.StencilAttachment = result.StencilSampled =
        result.Uses.ColorAttachment;
    result.SampleCounts = result.Uses.ColorAttachment ? 5U : 0U;
    result.MaxAttachmentMipLevels = result.Uses.ColorAttachment ? result.MaxMipLevels : 0;
    result.MaxAttachmentLayers = result.Uses.ColorAttachment ? 2048 : 0;
    if (reference::FormatBlendUnavailable)
    {
        result.Uses.Blendable = false;
    }
    result.MaxAttachmentCubeDimension = result.Uses.ColorAttachment ? result.MaxCubeDimension : 0;
    return result;
}
uint32 RasterColorAttachmentLimit() noexcept
{
    return 4;
}
uint32 RasterVertexStrideLimit() noexcept
{
    return Kind() == Backend::WebGL2 ? 252U : 256U;
}
bool GetDescriptorArenaUsage(internal::DescriptorArenaUsage&) noexcept
{
    return false;
}
BindingCapabilities BindingLimits() noexcept
{
    if (reference::HasBindingLimitOverride == true)
    {
        return reference::BindingLimitOverride;
    }
    if (reference::ProfileAvailable == false)
    {
        return {};
    }
    const bool hasNativeArrays = Kind() == Backend::Vulkan || Kind() == Backend::Metal;
    return
    {
        .MaxDynamicUniformBuffers = 16,
        .MaxDynamicStorageBuffers = Kind() == Backend::WebGL2 ? 0U : 8U,
        .MaxTextureArrayElements = hasNativeArrays == true ? internal::CurrentStorageLimits().DescriptorsPerSet : 1U,
        .MaxDescriptorsPerSet = hasNativeArrays == true ? internal::CurrentStorageLimits().DescriptorsPerSet
                                                        : static_cast<uint32>(internal::RASTER_BINDINGS),
        .HasUniformTextureIndexing = hasNativeArrays,
        .HasBindlessTextureIndexing = hasNativeArrays == true && internal::IsBindlessRequested() == true,
        .MaxBindings = static_cast<uint32>(RASTER_COMPUTE_BINDING_COUNT),
        .MaxUniformBuffersPerStage = 12,
        .MaxSampledTexturesPerStage =
            hasNativeArrays == true ? internal::CurrentStorageLimits().DescriptorsPerSet : 16U,
        .MaxSamplersPerStage = 16,
        .MaxUniformBuffersPerSet = static_cast<uint32>(RASTER_BINDING_COUNT),
        .MaxSamplersPerSet = static_cast<uint32>(RASTER_BINDING_COUNT),
        .HasBufferDescriptorArrays = Kind() == Backend::Vulkan,
        .HasSamplerDescriptorArrays = hasNativeArrays,
        .HasRuntimeTextureArrays = Kind() == Backend::Vulkan && internal::IsRuntimeTextureArrayRequested() == true,
        .HasPartiallyBoundArrays = hasNativeArrays,
    };
}
RasterCapabilities RasterLimits() noexcept
{
    if (reference::ProfileAvailable == false)
    {
        return {};
    }
    if (reference::OverrideRasterLimits)
    {
        return reference::RasterLimitOverride;
    }
    return {internal::GetResourceSizeLimit(usize{512} * 1024 * 1024),
            4096,
            256,
            16384,
            internal::CurrentStorageLimits().ResourcesPerKind,
            internal::CurrentStorageLimits().DrawsPerFrame,
            16,
            reference::HdrAvailable,
            internal::GetResourceSizeLimit(usize{512} * 1024 * 1024),
            reference::HasLineFill};
}
RasterStatus RasterCreateBuffer(usize slot,
                                const BufferDescription&,
                                ludus::foundation::BorrowedView<const uint8> bytes,
                                uint32 request) noexcept
{
    if (bytes.GetSize() > internal::LIFETIME_TRANSFER_BYTES)
    {
        return RasterStatus::OutOfMemory;
    }
    if (reference::BufferBytes[slot].TryResize(bytes.GetSize()) == false)
    {
        return RasterStatus::OutOfMemory;
    }
    std::memcpy(reference::BufferBytes[slot].GetData(), bytes.GetDataOrNull(), bytes.GetSize());
    reference::BufferSizes[slot] = bytes.GetSize();
    return Created(internal::RasterKind::Buffer, request);
}
RasterStatus RasterWriteBuffer(usize slot, BorrowedView<const BufferWrite> writes, uint32) noexcept
{
    if (reference::BufferWriteStatus != RasterStatus::Ready)
    {
        return reference::BufferWriteStatus;
    }
    for (const BufferWrite& write : writes)
    {
        std::memcpy(reference::BufferBytes[slot].GetData() + write.Offset,
                    write.Bytes.GetDataOrNull(),
                    write.Bytes.GetSize());
        reference::BufferWriteBytes += write.Bytes.GetSize();
    }
    ++reference::BufferWrites;
    return RasterStatus::Ready;
}
RasterStatus
RasterCreateTexture(usize slot, const TextureDescription& info, const TextureUpload& upload, uint32 request) noexcept
{
    reference::TextureDescriptions[slot] = info;
    usize size = 0;
    uint32 width = info.Width, height = info.Height;
    for (uint32 mip = 0; mip < info.MipLevels; ++mip)
    {
        size += usize{width} * height * 4;
        width = width > 1 ? width / 2 : 1;
        height = height > 1 ? height / 2 : 1;
    }
    if (info.Format == RasterFormat::Rgba8Unorm && info.Dimension == TextureDimension::D2 &&
        size <= internal::LIFETIME_TRANSFER_BYTES)
    {
        if (reference::TextureBytes[slot].TryResize(size) == false)
        {
            return RasterStatus::OutOfMemory;
        }
        std::memset(reference::TextureBytes[slot].GetData(), 0, size);
        if (info.Attachment == false && info.DeferredInitialization == false)
        {
            width = info.Width;
            height = info.Height;
            usize offset = 0;
            for (uint32 mip = 0; mip < info.MipLevels; ++mip)
            {
                const TextureMipUpload rows =
                    upload.Mips.IsEmpty() == true ? TextureMipUpload{0, upload.RowPitch} : upload.Mips[mip];
                for (uint32 row = 0; row < height; ++row)
                {
                    std::memcpy(reference::TextureBytes[slot].GetData() + offset + usize{row} * width * 4,
                                upload.Bytes.GetDataOrNull() + rows.Offset + usize{row} * rows.RowPitch,
                                usize{width} * 4);
                }
                offset += usize{width} * height * 4;
                width = width > 1 ? width / 2 : 1;
                height = height > 1 ? height / 2 : 1;
            }
        }
    }
    return Created(internal::RasterKind::Texture, request);
}
RasterStatus RasterCreateView(usize, const internal::RasterViewSource&, uint32 request) noexcept
{
    return Created(internal::RasterKind::View, request);
}
RasterStatus RasterCreateSampler(usize, const SamplerDescription&, uint32 request) noexcept
{
    return Created(internal::RasterKind::Sampler, request);
}
RasterStatus
RasterCreateShader(usize, const ShaderDescription&, const internal::RasterShaderInfo&, uint32 request) noexcept
{
    return Created(internal::RasterKind::Shader, request);
}
RasterStatus RasterCreateLayout(usize, const internal::RasterLayout&, uint32 request) noexcept
{
    return Created(internal::RasterKind::Layout, request);
}
RasterStatus RasterCreateSet(usize, const internal::RasterLayout&, const internal::RasterSet&, uint32 request) noexcept
{
    return Created(internal::RasterKind::Set, request);
}
RasterStatus RasterCreatePipeline(usize slot, const internal::RasterPipelineInfo& info, uint32 request) noexcept
{
    reference::Pipelines[slot] = info;
    return Created(internal::RasterKind::Pipeline, request);
}
void RasterSetDebugName(internal::RasterKind kind, usize slot, const internal::RasterDebugNames& names) noexcept
{
    reference::RecordAnnotation(reference::AnnotationEvent::NameObject, names.Name, kind, slot);
    if (reference::AnnotationCount == 0)
    {
        return;
    }
    reference::Annotation& entry = reference::Annotations[reference::AnnotationCount - 1];
    for (usize index = 0; index + 1 < entry.DepthName.GetSize() && names.DepthName[index] != '\0'; ++index)
    {
        entry.DepthName[index] = names.DepthName[index];
    }
}
void RasterDestroy(internal::RasterKind kind, usize) noexcept
{
    ++reference::Destroys[static_cast<usize>(kind)];
}
RasterStatus RasterDraw(const internal::RasterPacket& packet) noexcept
{
    reference::Packet = packet;
    ++reference::Draws;
    return reference::DrawResult;
}
RasterStatus RasterPreparePass(const internal::RasterPassInfo&) noexcept
{
    return reference::PassPrepare;
}
void RasterEndPass() noexcept
{
    reference::PassLabelsOpenAtPassEnd += reference::OpenPassLabels != 0 ? 1U : 0U;
}
#if defined(LUDUS_PLATFORM_MACOS)
RasterStatus PrepareMetalRecording(foundation::usize) noexcept
{
    return RasterStatus::Unsupported;
}
RasterStatus RecordMetalGroup(const internal::RasterPassInfo&, const internal::RecordingGroup&) noexcept
{
    return RasterStatus::Unsupported;
}
#endif
RasterStatus RasterBeginPass(const internal::RasterPassInfo& pass) noexcept
{
    reference::Pass = pass;
    ++reference::Passes;
    return reference::PassStart;
}
void RasterTextureBarrier(usize, RasterTextureUse use) noexcept
{
    ++reference::Barriers;
    reference::LastTextureUse = use;
}
RasterStatus RasterReserveSubmission() noexcept
{
    return reference::Submission;
}
void RasterSubmit(uint64 ordinal) noexcept
{
    if (reference::OwnerLimit > 1)
    {
        reference::Owners[internal::GetBoundOwnerSlot()].Submitted = ordinal;
        return;
    }
    reference::Submitted = ordinal;
}
uint64 RasterCompleted() noexcept
{
    ++reference::CompletionPolls;
    const auto token = reference::LossOnCompletion;
    reference::LossOnCompletion = 0;
    if (token != 0)
    {
        internal::Fail(token, StartupError::DeviceLost);
    }
    if (reference::OwnerLimit > 1)
    {
        return reference::Owners[internal::GetBoundOwnerSlot()].Completed;
    }
    const uint64 completed = reference::Completed;
    if (reference::ShouldCompleteAfterPoll == true)
    {
        reference::ShouldCompleteAfterPoll = false;
        reference::Completed = reference::Submitted;
    }
    return completed;
}
void RasterDiscardSubmission() noexcept
{
    ++reference::Discards;
}
UploadRingBackingScope GetUploadRingBacking(uint64& outBytes) noexcept
{
    outBytes = 0;
    for (const reference::UploadStaging& staging : reference::gUploadStaging)
    {
        outBytes += staging.Bytes.GetSize();
    }
    return UploadRingBackingScope::AllocatorBlocks;
}
bool LifetimeTransferAvailable(bool readback, usize slot) noexcept
{
    return reference::TransferOccupied[readback ? 1 : 0][slot] == false;
}
RasterStatus LifetimeUpload(usize transfer,
                            const BufferDescription&,
                            const internal::LifetimeUploadTarget& uploadTarget,
                            const uint8* bytes,
                            usize size) noexcept
{
    const auto buffer = uploadTarget.Buffer;
    const auto request = uploadTarget.Request;

    if (LifetimeTransferAvailable(false, transfer) == false)
    {
        return RasterStatus::CapacityExceeded;
    }
    if (reference::TransferStart != RasterStatus::Ready)
    {
        return reference::TransferStart;
    }
    reference::UploadStaging& staging = reference::gUploadStaging[transfer];
    if (staging.Bytes.TryResize(internal::CurrentStorageLimits().TransferBytes) == false ||
        reference::BufferBytes[buffer].TryResize(size) == false)
    {
        return RasterStatus::OutOfMemory;
    }
    const RasterStatus created = Created(internal::RasterKind::Buffer, request);
    if (created != RasterStatus::Ready && created != RasterStatus::Pending)
    {
        return created;
    }
    std::memcpy(staging.Bytes.GetData(), bytes, size);
    staging.CopyBytes = size;
    staging.Destination = buffer;
    reference::BufferSizes[buffer] = size;
    reference::Transfers[0][transfer] = RasterStatus::Pending;
    reference::TransferOccupied[0][transfer] = true;
    ++reference::Copies;
    return created;
}
RasterStatus LifetimeReadback(usize transfer, BufferRole, const internal::LifetimeCopyRange& range) noexcept
{
    const auto buffer = range.Buffer;
    const auto offset = range.Offset;
    const auto size = range.Size;
    if (LifetimeTransferAvailable(true, transfer) == false)
    {
        return RasterStatus::CapacityExceeded;
    }
    if (reference::TransferStart != RasterStatus::Ready)
    {
        return reference::TransferStart;
    }
    const auto* bytes = reference::BufferBytes[buffer].GetData();
    std::memcpy(reference::ReadbackBytes[transfer], bytes + offset, size);
    reference::Transfers[1][transfer] = RasterStatus::Pending;
    reference::TransferOccupied[1][transfer] = true;
    ++reference::Copies;
    return RasterStatus::Ready;
}
RasterStatus
LifetimeBufferUpdate(usize slot, BufferRole, const internal::LifetimeCopyRange& range, const uint8* bytes) noexcept
{
    if (reference::TransferStart != RasterStatus::Ready)
    {
        return reference::TransferStart;
    }
    std::memcpy(reference::BufferBytes[range.Buffer].GetData() + range.Offset, bytes, range.Size);
    reference::Transfers[0][slot] = RasterStatus::Pending;
    reference::TransferOccupied[0][slot] = true;
    ++reference::Copies;
    return RasterStatus::Ready;
}
namespace
{
usize ReferenceTexel(usize slot, const TextureRegion& region, uint32 row) noexcept
{
    const auto& info = reference::TextureDescriptions[slot];
    usize offset = 0;
    uint32 width = info.Width, height = info.Height;
    for (uint32 mip = 0; mip < region.Mip; ++mip)
    {
        offset += usize{width} * height * 4;
        width = width > 1 ? width / 2 : 1;
        height = height > 1 ? height / 2 : 1;
    }
    return offset + (usize{region.Y + row} * width + region.X) * 4;
}
} // namespace
RasterStatus LifetimeTextureTransfer(usize slot, const internal::TextureTransfer& info, const uint8* bytes) noexcept
{
    if (reference::TransferStart != RasterStatus::Ready)
    {
        return reference::TransferStart;
    }
    const bool readback = info.Operation == internal::TextureTransferOperation::Readback;
    const bool update = info.Operation == internal::TextureTransferOperation::Update;
    if (update == true &&
        reference::gUploadStaging[slot].Bytes.TryResize(internal::CurrentStorageLimits().TransferBytes) == false)
    {
        return RasterStatus::OutOfMemory;
    }
    const auto& region = readback ? info.SourceRegion : info.DestinationRegion;
    for (uint32 row = 0; row < region.Height; ++row)
    {
        const auto* source = update ? bytes + usize{row} * info.RowPitch
                                    : reference::TextureBytes[info.Source].GetData() +
                                          ReferenceTexel(info.Source, info.SourceRegion, row);
        auto* destination = readback ? reference::ReadbackBytes[slot] + usize{row} * info.RowPitch
                                     : reference::TextureBytes[info.Destination].GetData() +
                                           ReferenceTexel(info.Destination, info.DestinationRegion, row);
        std::memcpy(destination, source, usize{region.Width} * 4);
    }
    reference::Transfers[readback ? 1 : 0][slot] = RasterStatus::Pending;
    reference::TransferOccupied[readback ? 1 : 0][slot] = true;
    ++reference::Copies;
    return RasterStatus::Ready;
}
RasterStatus LifetimePollTransfer(bool readback, usize slot) noexcept
{
    const RasterStatus status = reference::Transfers[readback ? 1 : 0][slot];
    reference::UploadStaging& staging = reference::gUploadStaging[slot];
    if (readback == false && status == RasterStatus::Ready && staging.CopyBytes != 0)
    {
        std::memcpy(reference::BufferBytes[staging.Destination].GetData(), staging.Bytes.GetData(), staging.CopyBytes);
        staging.CopyBytes = 0;
    }
    return status;
}
RasterStatus LifetimeCopyReadback(usize slot, uint8* output, usize size) noexcept
{
    if (reference::ReadbackCopy == RasterStatus::Ready)
    {
        std::memcpy(output, reference::ReadbackBytes[slot], size);
    }
    else
    {
        output[0] = 0;
    } // Deliberately dirty backend scratch on failure.
    return reference::ReadbackCopy;
}
void LifetimeReleaseTransfer(bool readback, usize slot) noexcept
{
    reference::Transfers[readback ? 1 : 0][slot] = RasterStatus::Failed;
    reference::TransferOccupied[readback ? 1 : 0][slot] = false;
    if (readback == false)
    {
        reference::gUploadStaging[slot].CopyBytes = 0;
    }
}
void LifetimeReset() noexcept
{
    for (reference::UploadStaging& staging : reference::gUploadStaging)
    {
        staging.CopyBytes = 0;
        if (reference::RetainTransfersOnReset == false)
        {
            staging = {};
        }
    }
    if (reference::RetainTransfersOnReset == false)
    {
        for (auto& direction : reference::TransferOccupied)
        {
            for (auto& occupied : direction)
            {
                occupied = false;
            }
        }
    }
}
bool AllocatorBlockBytes(uint64& bytes) noexcept
{
    // The reference allocator models one backing allocation per cached upload slice.
    // It excludes destination buffers and the separate static readback fixture.
    bytes = 0;
    for (const reference::UploadStaging& staging : reference::gUploadStaging)
    {
        bytes += staging.Bytes.GetSize();
    }
    return true;
}
MeasurementAdapter TimingAdapter() noexcept
{
    return {};
}
RasterStatus TimingArm() noexcept
{
    if (reference::Timing.State == GpuTimingState::Armed || reference::Timing.State == GpuTimingState::Pending)
    {
        return RasterStatus::InvalidState;
    }
    if (reference::TimingAdmission != RasterStatus::Ready)
    {
        return reference::TimingAdmission;
    }
    reference::Timing = { .State = GpuTimingState::Armed };
    return RasterStatus::Ready;
}
GpuTiming TimingPoll() noexcept
{
    const auto result = reference::Timing;
    if (reference::TimingLossToken != 0)
    {
        const auto token = reference::TimingLossToken;
        reference::TimingLossToken = 0;
        internal::Fail(token, StartupError::DeviceLost);
    }
    return result;
}
void TimingReset() noexcept
{
    reference::Timing = {};
}
bool RasterAllocationBytes(internal::RasterKind, usize, uint64& output) noexcept
{
    output = reference::AllocationBytes;
    return reference::AllocationAvailable;
}
void RasterShutdown() noexcept {}
void RasterReset() noexcept
{
    reference::Owners[internal::GetBoundOwnerSlot()] = {};
    reference::Submitted = 0;
    reference::Completed = 0;
}
} // namespace ludus::graphics::rhi::backend

namespace ludus::graphics::rhi::backend
{
bool NativeInteropSupported() noexcept
{
    return reference::NativeAvailable && (Kind() == Backend::Vulkan || Kind() == Backend::Metal);
}
RasterStatus NativeDeviceSnapshot(NativeDeviceInfo& output) noexcept
{
    if (NativeInteropSupported() == false)
    {
        return RasterStatus::Unsupported;
    }
    if (const auto* source = internal::NativeDeviceRequest())
    {
        output = { .Identity = source->Identity, .InstanceApiVersion = source->InstanceApiVersion };
    }
    else
    {
        output =
        {
            .Identity =
            {
                .Api = Kind(),
                .Instance = NativeInstance{&reference::NativeObjects[0]},
                .PhysicalDevice = NativePhysicalDevice{&reference::NativeObjects[1]},
                .Device = NativeLogicalDevice{&reference::NativeObjects[2]},
                .CommandQueue = NativeCommandQueue{&reference::NativeObjects[3]},
            },
            .InstanceApiVersion = (1U << 22) | (1U << 12),
        };
    }
    return RasterStatus::Ready;
}
RasterStatus NativeTexturePublish(const internal::NativeTexturePublication& publication,
                                  NativeTextureInfo& output) noexcept
{
    const auto slot = publication.Lease;
    const auto textureSlot = publication.Texture;
    if (reference::NativePublishResult != RasterStatus::Ready)
    {
        return reference::NativePublishResult;
    }
    if (reference::NativeReadReleased.EnsureSlots(slot + 1) == false)
    {
        return internal::StorageFailure();
    }
    reference::NativeReadReleased[slot] = false;
    output.VulkanImage = NativeVulkanImage{textureSlot + 1};
    output.VulkanLayout = 5;
    ++reference::NativePublications;
    return RasterStatus::Ready;
}
RasterStatus NativeTextureRelease(usize slot) noexcept
{
    if (reference::NativeReadReleased[slot] == false)
    {
        reference::NativeReadReleased[slot] = true;
        ++reference::NativeReleases;
    }
    return reference::NativeLost ? RasterStatus::DeviceLost : RasterStatus::Pending;
}
RasterStatus NativeTexturePoll(usize slot, bool wait) noexcept
{
    if (reference::NativeLost)
    {
        return RasterStatus::DeviceLost;
    }
    if (reference::NativeReadReleased[slot] == false)
    {
        return RasterStatus::Pending;
    }
    return wait || reference::NativePending == false ? RasterStatus::Ready : RasterStatus::Pending;
}
void NativeTextureDestroy(usize) noexcept
{
    ++reference::NativeRetirements;
}
void NativeInteropDetachSurface() noexcept {}
void NativeInteropReset() noexcept {}
} // namespace ludus::graphics::rhi::backend

#include "internal/gpu_pass_timing_buffer.h"
#include "internal/gpu_scope_backend.h"
namespace ludus::graphics::rhi::backend
{
namespace
{
internal::GpuPassTimingBuffer gReferenceScopes;
}
} // namespace ludus::graphics::rhi::backend
namespace ludus::graphics::rhi::reference
{
void RecordAnnotation(AnnotationEvent event,
                      const char* nameOrNull,
                      internal::RasterKind kind,
                      foundation::usize slot) noexcept
{
    if (AnnotationCount == ANNOTATION_JOURNAL_CAPACITY)
    {
        return;
    }
    Annotation& entry = Annotations[AnnotationCount++];
    entry = { .Event = event, .Kind = kind, .Slot = slot };
    for (foundation::usize index = 0;
         nameOrNull != nullptr && index + 1 < entry.Name.GetSize() && nameOrNull[index] != '\0';
         ++index)
    {
        entry.Name[index] = nameOrNull[index];
    }
}
void RecordAnnotation(AnnotationEvent event, const char* nameOrNull) noexcept
{
    RecordAnnotation(event, nameOrNull, internal::RasterKind::Buffer, 0);
}
void CloseAnnotationScopes() noexcept
{
    for (foundation::uint32 closed = backend::gReferenceScopes.CloseScopes(); closed != 0; --closed)
    {
        RecordAnnotation(AnnotationEvent::CloseScope, nullptr);
    }
}
} // namespace ludus::graphics::rhi::reference
namespace ludus::graphics::rhi::backend
{
RasterStatus ArmPassTimings(bool) noexcept
{
    return RasterStatus::Unsupported;
}
GpuPassTimings PollPassTimings() noexcept
{
    return { .State = GpuTimingState::Unavailable };
}
RasterStatus BeginScope(const GpuScopeDescription& scope) noexcept
{
    if (gReferenceScopes.BeginScope(scope) == false)
    {
        return RasterStatus::CapacityExceeded;
    }
    reference::RecordAnnotation(reference::AnnotationEvent::BeginScope, scope.Name.GetData());
    return RasterStatus::Ready;
}
RasterStatus EndScope() noexcept
{
    if (gReferenceScopes.EndScope() == false)
    {
        return RasterStatus::InvalidState;
    }
    reference::RecordAnnotation(reference::AnnotationEvent::EndScope, nullptr);
    return RasterStatus::Ready;
}
internal::GpuScopePosition GetScopePosition() noexcept
{
    return gReferenceScopes.GetPosition();
}
void BeginPassLabel(const char* name) noexcept
{
    ++reference::OpenPassLabels;
    reference::RecordAnnotation(reference::AnnotationEvent::BeginPassLabel, name);
}
void EndPassLabel() noexcept
{
    if (reference::OpenPassLabels != 0)
    {
        --reference::OpenPassLabels;
        reference::RecordAnnotation(reference::AnnotationEvent::EndPassLabel, nullptr);
    }
}
void ResetPassTimings() noexcept
{
    // A reset discards the frame's commands, and with them every open region and label.
    reference::CloseAnnotationScopes();
    reference::OpenPassLabels = 0;
    gReferenceScopes.Reset();
}
} // namespace ludus::graphics::rhi::backend

namespace ludus::graphics::rhi::backend
{
bool IsMetalFxSpatialSupported() noexcept
{
    return reference::IsSpatialUpscaleAvailable;
}
RasterStatus SpatialUpscaleGrow(foundation::usize) noexcept
{
    return RasterStatus::Ready;
}
RasterStatus SpatialUpscaleCreate(foundation::usize, const SpatialUpscalerDescription&) noexcept
{
    ++reference::Creates[static_cast<foundation::usize>(internal::RasterKind::SpatialUpscaler)];
    return RasterStatus::Ready;
}
RasterStatus SpatialUpscaleEncode(foundation::usize, foundation::usize, foundation::usize) noexcept
{
    ++reference::SpatialUpscaleEncodes;
    return RasterStatus::Ready;
}
void SpatialUpscaleDestroy(foundation::usize) noexcept {}
} // namespace ludus::graphics::rhi::backend
