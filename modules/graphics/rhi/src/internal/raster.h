#pragma once

#include <ludus/foundation/base/types.h>
#include <ludus/foundation/containers/borrowed_view.hpp>

#include <ludus/graphics/rhi/gpu_scope.h>
#include <ludus/graphics/rhi/graph.h>
#include <ludus/graphics/rhi/native_compute.h>

#include "storage.h"
#include "texture.h"

namespace ludus::graphics::rhi
{
enum class UploadRingBackingScope : foundation::uint8;
}

namespace ludus::graphics::rhi::internal
{
inline constexpr foundation::usize RASTER_CAPACITY = 64;
inline constexpr foundation::usize RASTER_INVALID = foundation::usize{0xffffffffU};
inline constexpr foundation::usize RASTER_BINDINGS = RASTER_COMPUTE_BINDING_COUNT;
inline constexpr foundation::usize RASTER_DRAWS = 1024;
inline constexpr foundation::usize LIFETIME_BATCHES = 4;
inline constexpr foundation::usize LIFETIME_BATCH_DRAWS = 256;
inline constexpr foundation::usize LIFETIME_TRANSFERS = 4;
/// Transfer directions of a lifetime ring: upload (0) and readback (1).
inline constexpr foundation::usize LIFETIME_DIRECTIONS = 2;
inline constexpr foundation::usize LIFETIME_TRANSFER_BYTES = foundation::usize{256} * 1024;
/// Buffer slice offsets and sizes are whole 32-bit words.
inline constexpr foundation::usize BUFFER_ALIGNMENT_BYTES = 4;
/// R12a indirect command offsets/strides: the four-byte alignment Vulkan, Metal, WebGPU and
/// Direct3D 12 all require for argument buffers.
inline constexpr foundation::usize INDIRECT_ARGUMENT_ALIGNMENT_BYTES = 4;
/// R12a ordered single-command calls per indirect RasterDraw; bounds per-packet native work.
inline constexpr foundation::uint32 MAX_INDIRECT_COMMANDS_PER_DRAW = 64;
// Shared by callback requests and submission ordinals; zero stays exhausted.
template <typename T>
struct RasterSequence final
{
    T Next = 1;
    [[nodiscard]] T Take() noexcept
    {
        const T value = Next;
        Next = value == 0 || value == static_cast<T>(~T{0}) ? 0 : static_cast<T>(value + 1);
        return value;
    }
};
[[nodiscard]] inline foundation::uint64 RasterNextGeneration(foundation::uint64 value) noexcept
{
    return value == 0 || value == ~foundation::uint64{0} ? 0 : value + 1;
}
enum class RasterKind : foundation::uint8
{
    Buffer,
    Texture,
    View,
    Sampler,
    Shader,
    Layout,
    Set,
    Pipeline,
    ComputePipeline,
    SpatialUpscaler,
    RayGeometry,
    RayScene,
    RayProgram,
    RayBatch,
    Count
};
struct DescriptorArenaUsage final
{
    foundation::uint64 Pools = 0;
    foundation::uint64 ReservedDescriptors = 0;
};
struct RasterLayout final
{
    // Elements use their default member initializers; the check misreports them as zero enums.
    // NOLINTNEXTLINE(bugprone-invalid-enum-default-initialization)
    RasterBinding Entries[RASTER_BINDINGS]{};
    foundation::usize Count = 0;
    foundation::usize DescriptorCount = 0;
    [[nodiscard]] const RasterBinding& GetDescriptorBinding(foundation::usize descriptor) const noexcept
    {
        for (foundation::usize entry = 0; entry < Count; ++entry)
        {
            if (descriptor < Entries[entry].Count)
            {
                return Entries[entry];
            }
            descriptor -= Entries[entry].Count;
        }
        LUDUS_UNREACHABLE();
    }
    [[nodiscard]] foundation::uint32 GetArrayElement(foundation::usize descriptor) const noexcept
    {
        for (foundation::usize entry = 0; entry < Count; ++entry)
        {
            if (descriptor < Entries[entry].Count)
            {
                return static_cast<foundation::uint32>(descriptor);
            }
            descriptor -= Entries[entry].Count;
        }
        LUDUS_UNREACHABLE();
    }
};
// Dynamic offset of a slot. Compute-only slots after RASTER_BINDING_COUNT have none (ValidBinding).
LUDUS_INLINE foundation::uint32 GetBindingOffset(const RasterBindingOffsets& offsets,
                                                 foundation::uint32 binding) noexcept
{
    return binding < RASTER_BINDING_COUNT ? offsets.Bytes[binding] : 0;
}
// Vulkan and WebGPU consume dynamic offsets in increasing binding-number order.
// Thanks to Khronos Group, Vulkan Specification, vkCmdBindDescriptorSets,
// https://docs.vulkan.org/refpages/latest/refpages/source/vkCmdBindDescriptorSets.html
// for the ordering contract; snapshots remain immutable across every backend.
inline foundation::uint32 CollectDynamicOffsets(const RasterLayout& layout,
                                                const RasterBindingOffsets& offsets,
                                                foundation::uint32 (&outBytes)[RASTER_BINDINGS]) noexcept
{
    foundation::uint32 count = 0;
    for (foundation::usize binding = 0; binding < RASTER_BINDING_COUNT; ++binding)
    {
        for (foundation::usize entry = 0; entry < layout.Count; ++entry)
        {
            if (layout.Entries[entry].Binding == binding && layout.Entries[entry].HasDynamicOffset == true)
            {
                outBytes[count++] = offsets.Bytes[binding];
            }
        }
    }
    return count;
}
struct RasterShaderInfo final
{
    bool HasNativeRayStages = false;
    ShaderStage Stage = ShaderStage::Vertex;
    RasterLayout Layout;
    RasterShaderInput Inputs[16]{};
    foundation::usize InputCount = 0;
    foundation::uint32 WorkgroupSize[3]{1, 1, 1};
    char UniformBlocks[RASTER_BINDINGS][64]{};
    char TextureNames[RASTER_BINDINGS][64]{};
    foundation::uint32 TextureSamplers[RASTER_BINDINGS]{};
    bool ShouldPrepareAsynchronously = false;
    bool ShouldUseMetalDefaultOptimization = false;
    GpuDebugName DebugName;
};
struct RasterViewSource final
{
    foundation::usize Texture;
    TextureViewDescription View;
};
struct RasterSet final
{
    foundation::usize Layout = 0;
    RasterLayout Description;
    StorageArray<foundation::usize> Slots;
    StorageArray<foundation::usize> Offsets;
    StorageArray<foundation::usize> Sizes;
    StorageArray<bool> IsPopulated;
    [[nodiscard]] bool TryResize(foundation::usize count) noexcept
    {
        return Slots.TryResize(count) == true && Offsets.TryResize(count) == true && Sizes.TryResize(count) == true &&
               IsPopulated.TryResize(count) == true;
    }
    [[nodiscard]] bool TryCopyFrom(const RasterSet& source) noexcept
    {
        if (TryResize(source.Slots.GetSize()) == false)
        {
            return false;
        }
        Layout = source.Layout;
        Description = source.Description;
        for (foundation::usize descriptor = 0; descriptor < Slots.GetSize(); ++descriptor)
        {
            Slots[descriptor] = source.Slots[descriptor];
            Offsets[descriptor] = source.Offsets[descriptor];
            Sizes[descriptor] = source.Sizes[descriptor];
            IsPopulated[descriptor] = source.IsPopulated[descriptor];
        }
        return true;
    }
};
struct RasterPipelineInfo final
{
    foundation::usize Vertex = 0;
    foundation::usize Fragment = 0;
    foundation::usize Layout = 0;
    RasterVertexStream Streams[2]{};
    RasterVertexAttribute Attributes[16]{};
    foundation::usize StreamCount = 0;
    foundation::usize AttributeCount = 0;
    bool Depth = false;
    bool Blend = false;
    RasterTarget Target = RasterTarget::Surface;
    bool DepthWrite = true;
    RasterDepthCompare DepthCompare = RasterDepthCompare::Less;
    bool ShouldWriteColor = true;
    bool ShouldUseAlphaToCoverage = false;
    RasterFillMode FillMode = RasterFillMode::Solid;
    RasterFormat ColorFormats[4]{};
    foundation::usize ColorCount = 0;
    foundation::uint32 SampleCount = 1;
    bool Stencil = false;
    RasterStencilFace StencilFront{}, StencilBack{};
    foundation::uint32 StencilReadMask = 255, StencilWriteMask = 255, StencilReference = 0;
    bool ShouldPrepareAsynchronously = false;
    GpuDebugName DebugName;
};
struct ComputePipelineInfo final
{
    NativeComputePipelineDescription Native{};
    foundation::usize NativeSet = 0;
    foundation::usize Shader = 0;
    foundation::usize Layout = 0;
    foundation::uint32 WorkgroupSize[3]{1, 1, 1};
    bool ShouldPrepareAsynchronously = false;
    GpuDebugName DebugName;
};
struct ComputePacket final
{
    foundation::usize Pipeline = 0;
    foundation::usize Set = 0;
    foundation::uint32 Groups[3]{1, 1, 1};
    RasterBindingOffsets BindingOffsets{};
    foundation::uint32 DynamicOffsets[RASTER_BINDINGS]{};
    foundation::uint32 DynamicOffsetCount = 0;
    // R12a: StorageIndirect slot holding DispatchIndirectArguments, or RASTER_INVALID.
    foundation::usize Indirect = RASTER_INVALID;
    foundation::usize IndirectOffset = 0;
};
struct RasterPacket final
{
    foundation::usize Pipeline = 0;
    foundation::usize Set = 0;
    foundation::usize Vertices[2]{};
    foundation::usize Offsets[2]{};
    foundation::usize Sizes[2]{};
    // RASTER_INVALID for an R12a non-indexed indirect packet.
    foundation::usize Indices = 0;
    foundation::usize IndexOffset = 0;
    foundation::uint32 IndexCount = 0;
    foundation::uint32 InstanceCount = 0;
    bool Index32 = false;
    foundation::usize Indirect = RASTER_INVALID;
    foundation::usize IndirectOffset = 0;
    // Consecutive commands and their resolved nonzero stride; one command without Indirect.
    foundation::uint32 IndirectCount = 1;
    foundation::usize IndirectStride = 0;
    RasterBindingOffsets BindingOffsets{};
    foundation::uint32 DynamicOffsets[RASTER_BINDINGS]{};
    foundation::uint32 DynamicOffsetCount = 0;
};
// R12a command layout: consecutive commands, the bytes between them and one command's size.
// Grouped so call sites cannot swap the two byte quantities.
struct IndirectCommandLayout final
{
    foundation::uint32 Count = 0;
    foundation::usize Stride = 0;
    foundation::usize ArgumentBytes = 0;
};
// Bytes from the first command's offset through the last command's arguments,
// (Count - 1) * Stride + ArgumentBytes. False on overflow or a zero count.
[[nodiscard]] inline bool ComputeIndirectSpan(const IndirectCommandLayout& layout, foundation::usize& outSpan) noexcept
{
    if (layout.Count == 0)
    {
        return false;
    }
    const foundation::usize gaps = layout.Count - 1;
    const foundation::usize maximum = ~foundation::usize{0};
    if (gaps != 0 && layout.Stride > (maximum - layout.ArgumentBytes) / gaps)
    {
        return false;
    }
    outSpan = gaps * layout.Stride + layout.ArgumentBytes;
    return true;
}
// Argument size of one command in a validated indirect raster packet.
[[nodiscard]] inline foundation::usize GetIndirectArgumentBytes(const RasterPacket& packet) noexcept
{
    return packet.Indices == RASTER_INVALID ? sizeof(DrawIndirectArguments) : sizeof(IndexedIndirectArguments);
}
inline constexpr foundation::uint32 MAX_RECORDING_WORKERS = 2;
/// Frozen draw interval and optional logical label inside a physical raster group.
struct RecordingPass final
{
    foundation::usize FirstDraw = 0;
    foundation::usize DrawCount = 0;
    const char* NameOrNull = nullptr;
};
struct RecordingGroup final
{
    foundation::BorrowedView<const RasterPacket> Draws;
    foundation::BorrowedView<const RecordingPass> Passes;
    foundation::uint32 WorkerCount = 0;
};
struct RasterAttachmentInfo final
{
    foundation::usize View = RASTER_INVALID, Texture = RASTER_INVALID;
    foundation::usize ResolveView = RASTER_INVALID, ResolveTexture = RASTER_INVALID;
    foundation::uint32 Mip = 0, Layer = 0, ResolveMip = 0, ResolveLayer = 0;
    RasterFormat Format = RasterFormat::Rgba8Unorm;
    RasterLoad Load = RasterLoad::Clear;
    RasterStore Store = RasterStore::Store;
    foundation::float32 Clear[4]{0, 0, 0, 1};
};
struct RasterPassInfo final
{
    foundation::usize Texture = RASTER_INVALID;
    RasterPassDescription Description;
    RasterAttachmentInfo Colors[4]{};
    foundation::usize ColorCount = 0;
    foundation::uint32 Width = 0, Height = 0, SampleCount = 1;
    bool Stencil = false;
};
// Canonical rectangles stay top-left; API-specific Y conversion occurs only in backends.
struct RasterArea final
{
    RasterRectangle Viewport{}, Scissor{};
    bool Empty = false;
};
inline bool RasterResolveArea(const RasterPassDescription& pass,
                              foundation::uint32 width,
                              foundation::uint32 height,
                              RasterArea& area) noexcept
{
    const RasterRectangle full{0, 0, width, height};
    area.Viewport = pass.UseViewport ? pass.Viewport : full;
    const auto& v = area.Viewport;
    if (v.Width == 0 || v.Height == 0 || v.X > width || v.Y > height || v.Width > width - v.X ||
        v.Height > height - v.Y)
    {
        return false;
    }
    area.Scissor = pass.UseScissor ? pass.Scissor : full;
    auto& s = area.Scissor;
    if (s.X > width)
    {
        s.X = width;
    }
    if (s.Y > height)
    {
        s.Y = height;
    }
    if (s.Width > width - s.X)
    {
        s.Width = width - s.X;
    }
    if (s.Height > height - s.Y)
    {
        s.Height = height - s.Y;
    }
    area.Empty = s.Width == 0 || s.Height == 0;
    return true;
}
struct LifetimeUploadTarget final
{
    foundation::usize Buffer = 0;
    foundation::uint32 Request = 0;
};
struct LifetimeCopyRange final
{
    foundation::usize Buffer = 0;
    foundation::usize Offset = 0;
    foundation::usize Size = 0;
};
enum class TextureTransferOperation : foundation::uint8
{
    Update,
    Copy,
    Readback
};
struct TextureTransfer final
{
    TextureTransferOperation Operation = TextureTransferOperation::Update;
    foundation::usize Source = 0;
    foundation::usize Destination = 0;
    TextureRegion SourceRegion;
    TextureRegion DestinationRegion;
    foundation::usize RowPitch = 0;
    foundation::usize Size = 0;
};
bool IsBindlessRequested() noexcept;
bool IsBindlessRequired() noexcept;
void SetBindlessRequest(bool isRequested, bool isRequired = false) noexcept;
bool IsRuntimeTextureArrayRequested() noexcept;
bool IsRuntimeTextureArrayRequired() noexcept;
void SetRuntimeTextureArrayRequest(bool isRequested, bool isRequired = false) noexcept;
// R15b: the session should create an asynchronous compute queue.
bool IsAsyncComputeQueueRequested() noexcept;
void SetAsyncComputeQueueRequest(bool isRequested) noexcept;
// These hooks join the existing frame/loss owner, not a second session.
bool FrameOpen() noexcept;
bool ClaimRasterFrame() noexcept;
bool PrepareRasterFrame() noexcept;
void RasterBeginFrame() noexcept;
void RasterEndFrame(bool accepted) noexcept;
bool RasterFinishFrame() noexcept;
void ReleaseRasterResources() noexcept;
enum class RasterCallbacks : foundation::uint8
{
    One = 1,
    Two = 2,
    Three = 3
};
void RasterExpect(foundation::uint32 request, RasterCallbacks callbacks) noexcept;
// Captured identity of one preparation request in a resource table.
struct RasterRequestIdentity final
{
    RasterKind Kind = RasterKind::Shader;
    foundation::usize ResourceSlot = 0;
    foundation::uint32 Request = 0;
};
bool IsRasterRequestCurrent(RasterRequestIdentity identity) noexcept;
void RasterComplete(foundation::uint32 request, RasterStatus status) noexcept;
void RasterFail(foundation::uint32 request, RasterStatus status) noexcept;
void ResetLifetimeRecords() noexcept;
/// Native labels for one resource slot's objects; both terminated UTF-8, empty to clear.
struct RasterDebugNames final
{
    /// The resource's validated debug name.
    const char* Name = "";
    /// Label of a texture's private depth backing: Name plus "/Depth", or empty for an empty
    /// Name and for resources without depth backing.
    const char* DepthName = "";
};
} // namespace ludus::graphics::rhi::internal
namespace ludus::graphics::rhi::backend
{
RasterCapabilities RasterLimits() noexcept;
BindingCapabilities BindingLimits() noexcept;
bool GetDescriptorArenaUsage(internal::DescriptorArenaUsage& outUsage) noexcept;
foundation::uint32 RasterColorAttachmentLimit() noexcept;
ludus::foundation::uint32 RasterVertexStrideLimit() noexcept;
FormatCapabilities FormatLimits(RasterFormat) noexcept;
ComputeCapabilities ComputeLimits() noexcept;
RasterStorageCapabilities RasterStorageLimits() noexcept;
// R12a indirect profile; zero when indirect rendering is unavailable.
IndirectCapabilities IndirectLimits() noexcept;
// R15b created queues and adapter queue topology; zero topology when no asynchronous queue exists.
QueueCapabilities QueueLimits() noexcept;
RasterStatus
ComputeCreatePipeline(foundation::usize, const internal::ComputePipelineInfo&, foundation::uint32) noexcept;
RasterStatus ComputeEncode(const internal::ComputePacket&) noexcept;
void ComputeBufferBarrier(foundation::usize, GraphAccessMode) noexcept;
RasterStatus RasterGrow(internal::RasterKind, foundation::usize) noexcept;
RasterStatus RasterPrepareStorage() noexcept;
RasterStatus RasterCreateBuffer(foundation::usize,
                                const BufferDescription&,
                                ludus::foundation::BorrowedView<const foundation::uint8>,
                                foundation::uint32) noexcept;
/// Replace runs of an idle buffer's bytes; see WriteIdleBuffer. The last value is the record's current request.
RasterStatus RasterWriteBuffer(foundation::usize,
                               ludus::foundation::BorrowedView<const BufferWrite>,
                               foundation::uint32) noexcept;
RasterStatus
RasterCreateTexture(foundation::usize, const TextureDescription&, const TextureUpload&, foundation::uint32) noexcept;
RasterStatus RasterCreateView(foundation::usize, const internal::RasterViewSource&, foundation::uint32) noexcept;
RasterStatus RasterCreateSampler(foundation::usize, const SamplerDescription&, foundation::uint32) noexcept;
RasterStatus RasterCreateShader(foundation::usize,
                                const ShaderDescription&,
                                const internal::RasterShaderInfo&,
                                foundation::uint32) noexcept;
RasterStatus RasterCreateLayout(foundation::usize, const internal::RasterLayout&, foundation::uint32) noexcept;
RasterStatus RasterCreateSet(foundation::usize,
                             const internal::RasterLayout&,
                             const internal::RasterSet&,
                             foundation::uint32) noexcept;
RasterStatus RasterCreatePipeline(foundation::usize, const internal::RasterPipelineInfo&, foundation::uint32) noexcept;
void RasterDestroy(internal::RasterKind, foundation::usize) noexcept;
/// Apply validated debug names to a live buffer, texture, BLAS or TLAS; empty names
/// clear them. Best effort: backends without object labels ignore the call.
void RasterSetDebugName(internal::RasterKind kind,
                        foundation::usize slot,
                        const internal::RasterDebugNames& names) noexcept;
RasterStatus RasterDraw(const internal::RasterPacket&) noexcept;
RasterStatus RasterPreparePass(const internal::RasterPassInfo&) noexcept;
RasterStatus RasterBeginPass(const internal::RasterPassInfo&) noexcept;
#if defined(LUDUS_PLATFORM_MACOS) || defined(LUDUS_PLATFORM_IOS)
/// Whether the current Metal device executes command buffers recorded through parallel render encoders.
/// False on Apple's paravirtual device; PrepareMetalRecording then returns Unsupported.
bool IsMetalWorkerRecordingSupported() noexcept;
RasterStatus PrepareMetalRecording(foundation::usize workers) noexcept;
RasterStatus RecordMetalGroup(const internal::RasterPassInfo&, const internal::RecordingGroup&) noexcept;
#endif
void RasterEndPass() noexcept;
void RasterTextureBarrier(foundation::usize, RasterTextureUse) noexcept;
// Reserve mandatory completion bookkeeping before the first draw; submission
// cannot discover that its callback storage is exhausted after GPU work starts.
RasterStatus RasterReserveSubmission() noexcept;
void RasterDiscardSubmission() noexcept;
void RasterSubmit(foundation::uint64 ordinal) noexcept;
foundation::uint64 RasterCompleted() noexcept;
void RasterReset() noexcept;
void RasterShutdown() noexcept;
// Logical records can reset while an old browser callback still owns its cell.
bool LifetimeTransferAvailable(bool, foundation::usize) noexcept;
UploadRingBackingScope GetUploadRingBacking(foundation::uint64& outBytes) noexcept;
RasterStatus LifetimeUpload(foundation::usize,
                            const BufferDescription&,
                            const internal::LifetimeUploadTarget&,
                            const foundation::uint8*,
                            foundation::usize) noexcept;
RasterStatus LifetimeReadback(foundation::usize, BufferRole, const internal::LifetimeCopyRange&) noexcept;
RasterStatus LifetimeBufferUpdate(foundation::usize,
                                  BufferRole,
                                  const internal::LifetimeCopyRange&,
                                  const foundation::uint8*) noexcept;
RasterStatus
LifetimeTextureTransfer(foundation::usize, const internal::TextureTransfer&, const foundation::uint8*) noexcept;
RasterStatus LifetimePollTransfer(bool, foundation::usize) noexcept;
RasterStatus LifetimeCopyReadback(foundation::usize, foundation::uint8*, foundation::usize) noexcept;
void LifetimeReleaseTransfer(bool, foundation::usize) noexcept;
void LifetimeReset() noexcept;
} // namespace ludus::graphics::rhi::backend
