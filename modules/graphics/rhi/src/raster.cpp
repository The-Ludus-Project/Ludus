#include "internal/backend.h"
#include "internal/device.h"
#include <ludus/foundation/base/checked_integer.hpp>
#include <ludus/foundation/base/compiler.h>

#include "internal/gpu_scope_backend.h"
#include "internal/measurement.h"
#include "internal/native_interop.h"
#include "internal/owner.h"

#include <ludus/graphics/rhi/frame_producer.h>
#include <ludus/graphics/rhi/gpu_scope.h>
#include <ludus/graphics/rhi/graph.h>
#include <ludus/graphics/rhi/lifetime.h>
#include <ludus/graphics/rhi/pipeline_preparation.h>

#include "internal/lifecycle.h"
#include "internal/profile.h"
#include "internal/raster.h"
#include "internal/ray_backend.h"
#include "internal/resources.h"
#include "internal/shader_features.h"
#include "internal/spatial_upscale_backend.h"
#include "internal/surface.h"

#include <ludus/foundation/base/pointer.hpp>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/strings/static_string.hpp>
#include <ludus/foundation/time/time.hpp>

#include <new>
#include <string_view>

#include <cstring>

// Thanks to Khronos, "WebGL 2.0 Specification", sections 3.7.3 (buffer objects),
// 3.7.6 (textures) and 3.7.9 (drawing buffers), for the deliberately explicit
// range/packing and mesh-local indexed-draw boundaries:
// https://registry.khronos.org/webgl/specs/latest/2.0/
// Ownership/retention follows docs/architecture/rhi-gdi.md; this is the RHI's
// single portable registry. Backend objects never become public identities.
namespace ludus::graphics::rhi
{
namespace internal
{
struct RasterIdentity final
{
    foundation::uint64 Owner;
    foundation::usize Slot;
    foundation::uint64 Generation;
};
struct BindingArrayLocation final
{
    foundation::uint32 Binding = 0;
    foundation::uint32 Element = 0;
};
struct RasterAccess final
{
    static const BindingSetHandle& GetIndexSet(const RasterBindingIndex& index) noexcept
    {
        return index.mSet;
    }
    static foundation::uint32 GetIndexBinding(const RasterBindingIndex& index) noexcept
    {
        return index.mBinding;
    }
    static foundation::uint32 GetIndexElement(const RasterBindingIndex& index) noexcept
    {
        return index.mElement;
    }
    static void
    SetIndex(const BindingSetHandle& set, const BindingArrayLocation& location, RasterBindingIndex& outIndex) noexcept
    {
        outIndex.mSet = set;
        outIndex.mBinding = location.Binding;
        outIndex.mElement = location.Element;
    }
    template <typename T>
    static LUDUS_INLINE foundation::uint64 Owner(T handle) noexcept
    {
        if constexpr (requires { handle.mOwner; } == true)
        {
            return handle.mOwner;
        }
        else
        {
            return handle.Owner;
        }
    }
    template <typename T>
    static LUDUS_INLINE foundation::uint64 Generation(T handle) noexcept
    {
        if constexpr (requires { handle.mGeneration; } == true)
        {
            return handle.mGeneration;
        }
        else
        {
            return handle.Generation;
        }
    }
    template <typename T>
    static LUDUS_INLINE foundation::usize Slot(T handle) noexcept
    {
        if constexpr (requires { handle.mSlot; } == true)
        {
            return handle.mSlot == 0 ? RASTER_INVALID : handle.mSlot - 1;
        }
        else
        {
            return handle.Slot == 0 ? RASTER_INVALID : handle.Slot - 1;
        }
    }
    template <typename T>
    static LUDUS_INLINE void Set(T& outHandle, const RasterIdentity& identity) noexcept
    {
        if constexpr (requires { outHandle.mOwner; } == true)
        {
            outHandle.mOwner = identity.Owner;
            outHandle.mSlot = static_cast<foundation::uint32>(identity.Slot + 1);
            outHandle.mGeneration = identity.Generation;
        }
        else
        {
            outHandle.Owner = identity.Owner;
            outHandle.Slot = static_cast<foundation::uint32>(identity.Slot + 1);
            outHandle.Generation = identity.Generation;
        }
    }
};
} // namespace internal

namespace
{
using namespace foundation;
using namespace internal;
constexpr usize KINDS = static_cast<usize>(RasterKind::Count);
/// Appended to a texture's debug name to label its private depth backing, so a graphics
/// debugger tells the two attachments apart.
constexpr std::string_view DEPTH_DEBUG_NAME_SUFFIX = "/Depth";
/// A texture's debug name followed by DEPTH_DEBUG_NAME_SUFFIX.
using DepthDebugName = StaticString<GPU_SCOPE_NAME_BYTES - 1 + DEPTH_DEBUG_NAME_SUFFIX.size()>;
/// Uniform members start on a 32-bit word.
constexpr usize UNIFORM_MEMBER_ALIGNMENT_BYTES = 4;
constexpr usize MAX_UNIFORM_MEMBERS = 64;
/// Upload row pitches are aligned to four encoded bytes, even for one-channel formats.
constexpr usize TEXTURE_UPLOAD_PITCH_ALIGNMENT_BYTES = 4;
constexpr usize MAX_COLOR_ATTACHMENTS = 4;
constexpr uint32 STENCIL_MASK = 255;
constexpr uint32 TRIANGLE_VERTEX_COUNT = 3;
constexpr uint32 MAX_DRAW_INSTANCES = 0x7fffffffU;
/// Indices summarized by one precomputed maximum. Draw validation reads one maximum per whole block and
/// scans at most two partial blocks, instead of every index of every draw on every frame.
constexpr usize INDEX_MAXIMUM_BLOCK_INDICES = 256;
/// The 16-bit primitive-restart value; the 32-bit restart value is the largest uint32.
constexpr uint32 INDEX16_RESTART = 0xffffU;
/// Recorded maximum of a block holding a restart value. Like an out-of-range index, it never satisfies
/// index < VertexCount, so one range comparison rejects both.
constexpr uint32 RESTART_INDEX_MAXIMUM = 0xffffffffU;
struct CpuTextureRecord final
{
    StorageArray<uint8> Bytes;
    TextureMipUpload Mips[16];
};
struct RayRecordInfo final
{
    RaySceneProfile Profile = RaySceneProfile::StaticTriangles;
    StorageArray<usize> GeometrySlots;
    StorageArray<float32> TriangleUvs;
    uint32 OpaqueTriangleCount = 0;
    usize Scene = 0, Program = 0, Count = 0;
    RayAllocation Allocation;
    /// R16b refit topology of update-enabled geometry: vertex count and index values.
    usize VertexCount = 0;
    StorageArray<uint32> Indices;
    /// R16b refit topology of an update-enabled scene: per-instance native opacity flags.
    StorageArray<bool> IsInstanceOpaque;
    /// R16b build options; compacted geometry clears both.
    bool IsUpdatable = false;
    bool IsCompactable = false;
    /// R16b refit/compaction source of the same kind, retained only while this build is Pending.
    usize Source = 0;
    bool HasSource = false;
};
/// Owner-thread wall-clock history of one native raster pipeline creation (issue #1253). Diagnostic only;
/// it never enters the field-wise pipeline key, and other record kinds leave it zero.
struct PipelinePreparationHistory final
{
    /// Monotonic reading when RequestPipeline queued the native creation; zero for direct creation.
    uint64 RequestedNanoseconds = 0;
    /// Monotonic reading when native creation launched.
    uint64 LaunchedNanoseconds = 0;
    /// Monotonic reading when the owner thread observed the creation outcome.
    uint64 FinishedNanoseconds = 0;
    bool IsRequested = false;
    bool IsLaunched = false;
    bool IsFinished = false;
    bool IsReady = false;
    bool HasFirstUseMiss = false;
    bool HasBeenDrawn = false;
};
/// Device-session totals behind GetPipelinePreparationReport, reset with the raster registry.
struct PipelinePreparationTotals final
{
    uint64 NativeCreations = 0;
    uint64 SharedRequests = 0;
    uint64 FirstUseMisses = 0;
    uint64 FailedPreparations = 0;
    uint64 PreparationNanoseconds = 0;
};
struct Record final
{
    core::UniquePtr<RayRecordInfo> Ray;
    core::UniquePtr<CpuTextureRecord> CpuTexture;
    uint64 Owner = 0;
    uint64 Generation = 1;
    uint64 LastUse = 0;
    uint32 Request = 0;
    uint32 Callbacks = 0;
    usize References = 0;
    usize ExternalReads = 0;
    RasterStatus Status = RasterStatus::Failed;
    bool Published = false;
    bool InFrame = false;
    bool ServiceOwned = false;
    bool QueuedPipeline = false;
    BufferDescription Buffer;
    uint64 BufferRevision = 1;
    bool FrameBufferWritten = false;
    ComputePipelineInfo Compute;
    SpatialUpscalerDescription SpatialUpscaler;
    TextureDescription Texture;
    uint64 TextureRevision = 1;
    uint32 InitializedMips = 0;
    RasterTextureUse TextureUse = RasterTextureUse::Undefined;
    RasterTextureUse FrameTextureUse = RasterTextureUse::Undefined;
    bool ColorDefined = false;
    bool DepthDefined = false;
    bool FrameColorDefined = false;
    bool FrameDepthDefined = false;
    bool StencilDefined = false, FrameStencilDefined = false;
    StorageArray<uint8> AttachmentState, FrameAttachmentState;
    usize TextureSlot = 0;
    TextureViewDescription View;
    RasterShaderInfo Shader;
    RasterLayout Layout;
    RasterSet Set;
    RasterPipelineInfo Pipeline;
    StorageArray<uint8> Indices;
    /// Largest index (restart values as RESTART_INDEX_MAXIMUM) in each INDEX_MAXIMUM_BLOCK_INDICES block of
    /// Indices. Creation fills every block; RequestBufferUpdate refreshes the blocks it writes.
    StorageArray<uint32> IndexBlockMaxima;
    uint64 StorageBytes = 0;
    usize AuxiliaryHostBytes = 0;
    /// Diagnostic only; reset with the record, so a recycled slot starts unnamed.
    GpuDebugName DebugName;
    /// Raster pipeline preparation history; reset with the record.
    PipelinePreparationHistory Preparation;
};
constexpr usize RASTER_KINDS = static_cast<usize>(RasterKind::RayGeometry);
/// @brief Resource registry, callback requests and submission ordinals of one owner (R14c).
///
/// Handles carry the owner identity, so a record resolves only for the owner that created
/// it. Submission ordinals and completion are per owner and never order another owner.
struct RasterState final
{
    StorageTable<Record> Records[KINDS];
    RasterSequence<uint32> Requests;
    RasterSequence<uint64> Submissions;
    uint64 FrameSubmission = 0;
    PipelinePreparationTotals PipelinePreparation;
    uint64 FirstAcceptedSubmission = 0;
    uint64 LastAcceptedSubmission = 0;
    usize DrawCount = 0;
    usize NativeComputePassCount = 0;
    RasterPassInfo RasterPass;
    bool IsSurfaceColorDefined = true;
    bool IsSurfaceDepthDefined = false;
    bool IsGraphExecuting = false;
    bool ShouldBeginRasterPassAfterSpatialUpscale = false;
};
StaticArray<RasterState, MAX_DEVICE_OWNERS> gRasterStates{};
/// The raster registry of the bound owner slot.
RasterState& GetRasterState() noexcept
{
    return gRasterStates[GetBoundOwnerSlot()];
}
void ResetGraphRecords() noexcept;
RasterStatus ValidatePacketPass(const RasterPacket&, const RasterPassInfo&, bool) noexcept;
RasterStatus ComputeAdmission(DeviceHandle, bool = true) noexcept;
bool StorageRole(BufferRole role) noexcept
{
    return role == BufferRole::Storage || role == BufferRole::StorageVertex || role == BufferRole::StorageIndirect;
}
bool BufferBinding(RasterBindingKind kind) noexcept
{
    return kind == RasterBindingKind::UniformBuffer || kind == RasterBindingKind::StorageRead ||
           kind == RasterBindingKind::StorageReadWrite;
}
void RetainPacketTextures(const RasterPacket&) noexcept;

Record& At(RasterKind kind, usize slot) noexcept
{
    return GetRasterState().Records[static_cast<usize>(kind)][slot];
}
/// Stamp the launch of one native raster pipeline creation on the owner thread.
void BeginPipelinePreparation(Record& inoutRecord) noexcept
{
    inoutRecord.Preparation.LaunchedNanoseconds = time::NowTicks();
    inoutRecord.Preparation.IsLaunched = true;
    ++GetRasterState().PipelinePreparation.NativeCreations;
}
/// Stamp the first observed final outcome of a launched creation; Pending and later outcomes are ignored.
void FinishPipelinePreparation(Record& inoutRecord, RasterStatus status) noexcept
{
    PipelinePreparationHistory& history = inoutRecord.Preparation;
    if (history.IsLaunched == false || history.IsFinished == true || status == RasterStatus::Pending)
    {
        return;
    }
    const uint64 now = time::NowTicks();
    history.FinishedNanoseconds = now < history.LaunchedNanoseconds ? history.LaunchedNanoseconds : now;
    history.IsFinished = true;
    history.IsReady = status == RasterStatus::Ready;
    if (history.IsReady == true)
    {
        GetRasterState().PipelinePreparation.PreparationNanoseconds +=
            history.FinishedNanoseconds - history.LaunchedNanoseconds;
    }
    else
    {
        ++GetRasterState().PipelinePreparation.FailedPreparations;
    }
}
/// Record that a draw-time use found a pipeline still preparing; each pipeline counts once.
void NoteFirstUseMiss(Record& inoutPipeline) noexcept
{
    if (inoutPipeline.Status == RasterStatus::Pending && inoutPipeline.Preparation.HasFirstUseMiss == false)
    {
        inoutPipeline.Preparation.HasFirstUseMiss = true;
        ++GetRasterState().PipelinePreparation.FirstUseMisses;
    }
}
/// Copy one pipeline record's history into the public report shape.
void DescribePipelinePreparation(const Record& pipeline, PipelinePreparation& outPreparation) noexcept
{
    const PipelinePreparationHistory& history = pipeline.Preparation;
    PipelinePreparation preparation;
    preparation.IsLaunched = history.IsLaunched;
    preparation.IsReady = history.IsReady;
    preparation.HasFailed = history.IsFinished == true && history.IsReady == false;
    preparation.HasFirstUseMiss = history.HasFirstUseMiss;
    preparation.HasBeenDrawn = history.HasBeenDrawn;
    if (history.IsRequested == true && history.IsLaunched == true &&
        history.LaunchedNanoseconds >= history.RequestedNanoseconds)
    {
        preparation.QueueSeconds =
            time::ToSeconds(time::Duration{history.LaunchedNanoseconds - history.RequestedNanoseconds});
    }
    if (history.IsFinished == true)
    {
        preparation.PreparationSeconds =
            time::ToSeconds(time::Duration{history.FinishedNanoseconds - history.LaunchedNanoseconds});
    }
    outPreparation = preparation;
}
RasterStatus Admission(DeviceHandle device, bool shouldMutate = true) noexcept
{
    const RasterStatus status = ValidateDeviceReadiness(device);
    if (status != RasterStatus::Ready)
    {
        return status;
    }
    // Resource preparation can precede complete draw-profile admission (D3a).
    if (CurrentDeviceProfile().Raster.MaxBufferSize == 0)
    {
        return RasterStatus::Unsupported;
    }
    return shouldMutate == true && FrameOpen() == true ? RasterStatus::InvalidState : RasterStatus::Ready;
}
template <typename T>
Record* Resolve(T handle, RasterKind kind, bool published = true) noexcept
{
    const auto slot = RasterAccess::Slot(handle);
    if (slot >= GetRasterState().Records[static_cast<usize>(kind)].GetSize() || RasterAccess::Owner(handle) == 0)
    {
        return nullptr;
    }
    auto& record = At(kind, slot);
    return record.Owner == DeviceOwner() && record.Owner == RasterAccess::Owner(handle) &&
                   record.Generation == RasterAccess::Generation(handle) && (published == false || record.Published)
               ? &record
               : nullptr;
}
void Retain(RasterKind kind, usize slot) noexcept
{
    ++At(kind, slot).References;
}
void Release(RasterKind kind, usize slot) noexcept
{
    --At(kind, slot).References;
}
void Dependencies(Record& record, RasterKind kind, bool retain) noexcept
{
    const auto reference = [retain](RasterKind dependency, usize slot) noexcept {
        if (retain)
        {
            Retain(dependency, slot);
        }
        else
        {
            Release(dependency, slot);
        }
    };
    if (kind == RasterKind::View)
    {
        reference(RasterKind::Texture, record.TextureSlot);
    }
    else if (kind == RasterKind::Pipeline)
    {
        reference(RasterKind::Shader, record.Pipeline.Vertex);
        reference(RasterKind::Shader, record.Pipeline.Fragment);
        reference(RasterKind::Layout, record.Pipeline.Layout);
    }
    else if (kind == RasterKind::ComputePipeline)
    {
        if (record.Compute.Native.SubmitOrNull != nullptr)
        {
            reference(RasterKind::Set, RasterAccess::Slot(record.Compute.Native.Bindings));
            if (retain == true)
            {
                record.Compute.Native.RetainOrNull(record.Compute.Native.ContextOrNull);
            }
            else
            {
                record.Compute.Native.ReleaseOrNull(record.Compute.Native.ContextOrNull);
            }
        }
        else
        {
            reference(RasterKind::Shader, record.Compute.Shader);
        }
        reference(RasterKind::Layout, record.Compute.Layout);
    }
    else if (kind == RasterKind::RayScene)
    {
        for (auto slot : record.Ray->GeometrySlots)
        {
            reference(RasterKind::RayGeometry, slot);
        }
    }
    if ((kind == RasterKind::RayGeometry || kind == RasterKind::RayScene) && record.Ray.Get() != nullptr &&
        record.Ray->HasSource == true)
    {
        reference(kind, record.Ray->Source);
    }
    else if (kind == RasterKind::RayBatch)
    {
        reference(RasterKind::RayProgram, record.Ray->Program);
        reference(RasterKind::RayScene, record.Ray->Scene);
    }
    else if (kind == RasterKind::Set)
    {
        const RasterLayout& layout = record.Set.Description;
        for (usize i = 0; i < layout.DescriptorCount; ++i)
        {
            const RasterBindingKind type = layout.GetDescriptorBinding(i).Kind;
            reference(BufferBinding(type)                   ? RasterKind::Buffer
                      : ViewBinding(type)                   ? RasterKind::View
                      : type == RasterBindingKind::RayScene ? RasterKind::RayScene
                                                            : RasterKind::Sampler,
                      record.Set.Slots[i]);
        }
        reference(RasterKind::Layout, record.Set.Layout);
    }
}
// Retires what `completed`, a RasterCompleted() result, no longer needs. A caller that also reports
// completion passes the value it reports, so a frame finishing in between cannot be reported as
// outstanding after its resources were released.
void Collect(uint64 completed) noexcept
{
    for (usize kind = static_cast<usize>(RasterKind::RayGeometry); kind < KINDS; ++kind)
    {
        StorageTable<Record>& pool = GetRasterState().Records[kind];
        for (usize slot = 0; slot < pool.GetSize(); ++slot)
        {
            Record& record = GetRasterState().Records[kind][slot];
            if (record.Owner != 0 && record.Status == RasterStatus::Pending)
            {
                record.Status = backend::RayPoll(static_cast<RasterKind>(kind), slot);
            }
            // R16b: a refit or compacted copy reads its source only until the native work completes.
            if (record.Owner != 0 && record.Status != RasterStatus::Pending && record.Ray.Get() != nullptr &&
                record.Ray->HasSource == true)
            {
                Release(static_cast<RasterKind>(kind), record.Ray->Source);
                record.Ray->HasSource = false;
            }
        }
    }
    StorageTable<Record>& nativePipelines = GetRasterState().Records[static_cast<usize>(RasterKind::ComputePipeline)];
    for (usize slot = 0; slot < nativePipelines.GetSize(); ++slot)
    {
        Record& pipeline = nativePipelines[slot];
        if (pipeline.Owner != 0 && pipeline.Status == RasterStatus::Pending &&
            pipeline.Compute.Native.SubmitOrNull != nullptr)
        {
            pipeline.Status = backend::ComputeCreatePipeline(slot, pipeline.Compute, pipeline.Request);
        }
    }
    // Acyclic dependencies can expose another detached record in each pass.
    for (usize pass = 0; pass < KINDS; ++pass)
    {
        bool hasRetiredResources = false;
        for (usize kind = KINDS; kind-- > 0;)
        {
            for (usize slot = 0; slot < GetRasterState().Records[kind].GetSize(); ++slot)
            {
                Record& record = GetRasterState().Records[kind][slot];
                if (record.Owner == 0 || record.References != 0 || record.Status == RasterStatus::Pending ||
                    record.Callbacks != 0 || record.LastUse > completed)
                {
                    continue;
                }
                backend::RasterDestroy(static_cast<RasterKind>(kind), slot);
                ReleaseResourceStorage(record.StorageBytes);
                Dependencies(record, static_cast<RasterKind>(kind), false);
                const auto generation = RasterNextGeneration(record.Generation);
                ReleaseHostStorage(record.AuxiliaryHostBytes);
                record.CpuTexture.Reset();
                record.Ray.Reset();
                record = {};
                record.Generation = generation;
                hasRetiredResources = true;
            }
        }
        // A pass that released nothing changed no dependency references. Another
        // complete scan would observe the same records, even in an idle device.
        if (hasRetiredResources == false)
        {
            break;
        }
    }
}
void Collect() noexcept
{
    Collect(backend::RasterCompleted());
}
RasterStatus Reserve(RasterKind kind, usize& slot) noexcept
{
    StorageTable<Record>& records = GetRasterState().Records[static_cast<usize>(kind)];
    bool exhausted = false;
    const auto limit = static_cast<usize>(kind) < RASTER_KINDS ? usize{CurrentDeviceProfile().Raster.ResourcesPerKind}
                                                               : usize{CurrentStorageLimits().RayResourcesPerKind};
    for (slot = 0; slot < limit; ++slot)
    {
        if (slot == records.GetSize())
        {
            const auto remaining = limit - slot;
            const auto size = slot + (remaining < 64 ? remaining : 64);
            if (records.EnsureSlots(size) == false)
            {
                return StorageFailure();
            }
        }
        auto& record = records[slot];
        if (record.Owner != 0)
        {
            continue;
        }
        if (record.Generation == 0)
        {
            exhausted = true;
            continue;
        }
        if (GetRasterState().Requests.Next == 0)
        {
            return RasterStatus::IdentityExhausted;
        }
        const RasterStatus grown = kind == RasterKind::SpatialUpscaler       ? backend::SpatialUpscaleGrow(slot + 1)
                                   : static_cast<usize>(kind) < RASTER_KINDS ? backend::RasterGrow(kind, slot + 1)
                                                                             : RasterStatus::Ready;
        if (grown != RasterStatus::Ready)
        {
            return grown;
        }
        record.Owner = DeviceOwner();
        record.References = 1;
        record.Request = GetRasterState().Requests.Take();
        record.Status = RasterStatus::Pending;
        return RasterStatus::Ready;
    }
    return exhausted ? RasterStatus::IdentityExhausted : RasterStatus::CapacityExceeded;
}
template <typename T, typename Create>
RasterStatus Publish(RasterKind kind, T& output, Create create, uint64 storageBytes = 0) noexcept
{
    if (RasterAccess::Owner(output) != 0)
    {
        return RasterStatus::InvalidState;
    }
    usize slot = 0;
    // Thanks to Andre Weissflog for the resource pool discussion in "A Tour of sokol_gfx.h" (2017),
    // "Under The Hood" (https://floooh.github.io/2017/07/29/sokol-gfx-tour.html#under-the-hood).
    // Collect once before both byte and slot admission so eligible storage can be reclaimed.
    Collect();
    if (internal::GetStartup().State != StartupState::Ready)
    {
        return internal::GetStartup().State == StartupState::DeviceLost ? RasterStatus::DeviceLost
                                                                        : RasterStatus::Failed;
    }
    if (ReserveResourceStorage(storageBytes) == false)
    {
        return StorageFailure();
    }
    const auto reservation = Reserve(kind, slot);
    if (reservation != RasterStatus::Ready)
    {
        ReleaseResourceStorage(storageBytes);
        return reservation;
    }
    auto& record = At(kind, slot);
    record.StorageBytes = storageBytes;
    const auto result = create(slot, record);
    if (record.Owner == 0)
    {
        return internal::GetStartup().State == StartupState::DeviceLost ? RasterStatus::DeviceLost
                                                                        : RasterStatus::Failed;
    }
    // Spontaneous error-scope callbacks may have updated Status inside create.
    if (result != RasterStatus::Ready && result != RasterStatus::Pending)
    {
        backend::RasterDestroy(kind, slot);
        ReleaseResourceStorage(record.StorageBytes);
        const auto generation = record.Generation;
        ReleaseHostStorage(record.AuxiliaryHostBytes);
        record.CpuTexture.Reset();
        record.Ray.Reset();
        record = {};
        record.Generation = generation;
        return result;
    }
    if (record.Status == RasterStatus::Pending)
    {
        record.Status = result;
    }
    // Refit and compaction publish distinct objects. Snapshot the source only after the
    // backend has accepted the build, while its same-kind source is still retained.
    if (record.Ray.Get() != nullptr && record.Ray->HasSource == true)
    {
        record.DebugName = At(kind, record.Ray->Source).DebugName;
        if (record.DebugName.Text[0] != '\0')
        {
            backend::RasterSetDebugName(kind, slot, { .Name = record.DebugName.Text.GetData() });
        }
    }
    Dependencies(record, kind, true);
    record.Published = true;
    RasterAccess::Set(output, {record.Owner, slot, record.Generation});
    return result;
}
bool ValidBinding(const RasterBinding& binding) noexcept
{
    const auto visibility = static_cast<uint8>(binding.Visibility);
    const usize slotCount = binding.Visibility == RasterVisibility::Compute ? RASTER_BINDINGS : RASTER_BINDING_COUNT;
    if (binding.Binding >= slotCount || visibility < static_cast<uint8>(RasterVisibility::Vertex) ||
        visibility > static_cast<uint8>(RasterVisibility::Compute) ||
        (binding.Binding >= RASTER_BINDING_COUNT &&
         ((binding.Kind != RasterBindingKind::Texture2D && binding.Kind != RasterBindingKind::StorageRead) ||
          binding.HasDynamicOffset == true)) ||
        (binding.HasDynamicOffset == true && BufferBinding(binding.Kind) == false) || binding.Count == 0 ||
        (binding.Count != 1 && binding.HasDynamicOffset == true) ||
        (binding.Count > 1 &&
         (binding.Kind == RasterBindingKind::TextureDepth2D || binding.Kind == RasterBindingKind::TextureStencil2D)) ||
        (binding.IsRuntimeSized == true &&
         (TextureBinding(binding.Kind) == false || binding.Kind == RasterBindingKind::TextureDepth2D ||
          binding.Kind == RasterBindingKind::TextureStencil2D)) ||
        (binding.HasPartialBinding == true && binding.Count == 1 && binding.IsRuntimeSized == false) ||
        static_cast<uint8>(binding.Indexing) > static_cast<uint8>(RasterBindingIndexing::NonUniform) ||
        (binding.Count == 1 && binding.IsRuntimeSized == false &&
         binding.Indexing != RasterBindingIndexing::Constant) ||
        (binding.Count > 1 && TextureBinding(binding.Kind) == false &&
         binding.Indexing != RasterBindingIndexing::Constant))
    {
        return false;
    }
    // Byte addressing describes how a shader reads a storage buffer; no other kind has that choice.
    if (binding.IsByteAddressed == true && binding.Kind != RasterBindingKind::StorageRead &&
        binding.Kind != RasterBindingKind::StorageReadWrite)
    {
        return false;
    }
    if (binding.Kind == RasterBindingKind::RayScene)
    {
        return binding.Visibility == RasterVisibility::Compute && binding.Count == 1 && binding.MinSize == 0 &&
               binding.HasDynamicOffset == false && binding.HasPartialBinding == false &&
               binding.RayProfile <= RaySceneProfile::TriangleMotion;
    }
    if (binding.RayProfile != RaySceneProfile::StaticTriangles)
    {
        return false;
    }
    if (binding.Kind == RasterBindingKind::UniformBuffer)
    {
        return binding.MinSize > 0 && binding.MinSize <= 16384;
    }
    if (binding.Kind == RasterBindingKind::StorageRead || binding.Kind == RasterBindingKind::StorageReadWrite)
    {
        // R12b: reads in any one stage set; writes only in compute or fragment shaders.
        // The enabled range is a capability, checked by ValidateLayoutCapabilities.
        return (binding.Kind == RasterBindingKind::StorageRead || binding.Visibility == RasterVisibility::Compute ||
                binding.Visibility == RasterVisibility::Fragment) &&
               binding.MinSize > 0 && binding.MinSize % sizeof(uint32) == 0;
    }
    if (StorageTextureBinding(binding.Kind) == true)
    {
        const bool hasSupportedAccess =
            binding.Kind == RasterBindingKind::StorageTexture2D
                ? (binding.Visibility == RasterVisibility::Compute || binding.Visibility == RasterVisibility::Fragment)
                : (binding.Visibility == RasterVisibility::Compute &&
                   binding.StorageFormat == RasterFormat::Rgba8Unorm);
        return hasSupportedAccess == true && binding.Count == 1 && binding.MinSize == 0 &&
               binding.HasPartialBinding == false && binding.IsRuntimeSized == false &&
               IsStorageTextureFormat(binding.StorageFormat) == true;
    }
    return (binding.Visibility != RasterVisibility::Compute ||
            (binding.Count == 1 &&
             (binding.Kind == RasterBindingKind::Texture2D || binding.Kind == RasterBindingKind::TextureDepth2D))) &&
           (TextureBinding(binding.Kind) == true || binding.Kind == RasterBindingKind::Sampler) && binding.MinSize == 0;
}
bool CopyLayout(ludus::foundation::BorrowedView<const RasterBinding> entries, RasterLayout& outLayout) noexcept
{
    if (entries.IsValid() == false || entries.GetSize() > RASTER_BINDINGS)
    {
        return false;
    }
    outLayout.Count = entries.GetSize();
    outLayout.DescriptorCount = 0;
    for (usize i = 0; i < entries.GetSize(); ++i)
    {
        if (ValidBinding(entries[i]) == false)
        {
            return false;
        }
        for (usize j = 0; j < i; ++j)
        {
            if (entries[i].Binding == entries[j].Binding)
            {
                return false;
            }
        }
        if (TryAdd(outLayout.DescriptorCount, usize{entries[i].Count}, outLayout.DescriptorCount) == false)
        {
            return false;
        }
        if (entries[i].IsRuntimeSized == true)
        {
            for (const RasterBinding& candidate : entries)
            {
                if (candidate.Binding > entries[i].Binding ||
                    (candidate.IsRuntimeSized == true && candidate.Binding != entries[i].Binding))
                {
                    return false;
                }
            }
        }
        outLayout.Entries[i] = entries[i];
    }
    for (usize entry = 0; entry < entries.GetSize(); ++entry)
    {
        if (entries[entry].IsRuntimeSized == false)
        {
            continue;
        }
        if (entries[entry].Binding != RUNTIME_BINDING_ARRAY_SLOT)
        {
            return false;
        }
        bool hasLengthBinding = false;
        for (usize candidate = 0; candidate < outLayout.Count; ++candidate)
        {
            const RasterBinding& binding = outLayout.Entries[candidate];
            if (binding.Binding != RUNTIME_BINDING_LENGTH_SLOT)
            {
                continue;
            }
            hasLengthBinding = true;
            if (binding.Kind != RasterBindingKind::UniformBuffer || binding.MinSize != RUNTIME_BINDING_LENGTH_BYTES ||
                binding.Count != 1 || binding.HasDynamicOffset == true || binding.HasPartialBinding == true ||
                (static_cast<uint8>(binding.Visibility) & static_cast<uint8>(entries[entry].Visibility)) !=
                    static_cast<uint8>(entries[entry].Visibility))
            {
                return false;
            }
        }
        if (hasLengthBinding == false)
        {
            if (outLayout.Count == RASTER_BINDINGS)
            {
                return false;
            }
            outLayout.Entries[outLayout.Count++] =
            {
                .Binding = RUNTIME_BINDING_LENGTH_SLOT,
                .Kind = RasterBindingKind::UniformBuffer,
                .Visibility = entries[entry].Visibility,
                .MinSize = RUNTIME_BINDING_LENGTH_BYTES,
            };
            if (TryAdd(outLayout.DescriptorCount, usize{1}, outLayout.DescriptorCount) == false)
            {
                return false;
            }
        }
    }
    return true;
}
bool IsRaySceneProfileSupported(RaySceneProfile profile, const RayCapabilities& capabilities) noexcept
{
    switch (profile)
    {
        case RaySceneProfile::StaticTriangles:
            return capabilities.StaticTriangles == true && capabilities.InlineQueries == true;
        case RaySceneProfile::Procedural:
            return capabilities.ProceduralIntersections;
        case RaySceneProfile::TriangleMotion:
            return capabilities.Motion;
    }
    return false;
}
RasterStatus ValidateLayoutCapabilities(const RasterLayout& layout) noexcept
{
    const BindingCapabilities capabilities = backend::BindingLimits();
    if (layout.DescriptorCount > capabilities.MaxDescriptorsPerSet || layout.Count > capabilities.MaxBindings)
    {
        return RasterStatus::Unsupported;
    }
    bool hasRayScene = false;
    for (usize entry = 0; entry < layout.Count; ++entry)
    {
        if (layout.Entries[entry].Kind == RasterBindingKind::StorageTexture2DReadWrite &&
            backend::Kind() != Backend::Vulkan && backend::Kind() != Backend::Metal)
        {
            return RasterStatus::Unsupported;
        }
        if (layout.Entries[entry].Kind == RasterBindingKind::RayScene)
        {
            if (hasRayScene == true)
            {
                return RasterStatus::Unsupported;
            }
            hasRayScene = true;
        }
    }
    uint32 totalUniforms = 0;
    uint32 totalSamplers = 0;
    for (usize entry = 0; entry < layout.Count; ++entry)
    {
        totalUniforms +=
            layout.Entries[entry].Kind == RasterBindingKind::UniformBuffer ? layout.Entries[entry].Count : 0U;
        totalSamplers += layout.Entries[entry].Kind == RasterBindingKind::Sampler ? layout.Entries[entry].Count : 0U;
    }
    if (totalUniforms > capabilities.MaxUniformBuffersPerSet || totalSamplers > capabilities.MaxSamplersPerSet)
    {
        return RasterStatus::Unsupported;
    }
    for (uint32 stage = 1; stage <= 4; stage <<= 1U)
    {
        uint32 uniforms = 0;
        uint32 sampled = 0;
        uint32 samplers = 0;
        uint32 storage = 0;
        uint32 storageTextures = 0;
        bool hasStorageWrite = false;
        for (usize entry = 0; entry < layout.Count; ++entry)
        {
            const RasterBinding& binding = layout.Entries[entry];
            if (binding.Binding >= capabilities.MaxBindings)
            {
                return RasterStatus::Unsupported;
            }
            if ((static_cast<uint32>(binding.Visibility) & stage) == 0)
            {
                continue;
            }
            uniforms += binding.Kind == RasterBindingKind::UniformBuffer ? binding.Count : 0U;
            sampled += TextureBinding(binding.Kind) == true ? binding.Count : 0U;
            samplers += binding.Kind == RasterBindingKind::Sampler ? binding.Count : 0U;
            storage +=
                binding.Kind == RasterBindingKind::StorageRead || binding.Kind == RasterBindingKind::StorageReadWrite
                    ? binding.Count
                    : 0U;
            storageTextures += StorageTextureBinding(binding.Kind) == true ? binding.Count : 0U;
            hasStorageWrite = hasStorageWrite == true || binding.Kind == RasterBindingKind::StorageReadWrite;
        }
        // Raster stages use the independently negotiated R12b counts; compute keeps R4/R18c.
        const RasterStorageCapabilities rasterStorage = backend::RasterStorageLimits();
        const uint32 storageLimit =
            stage == static_cast<uint32>(RasterVisibility::Vertex)     ? rasterStorage.MaxVertexStorageBuffers
            : stage == static_cast<uint32>(RasterVisibility::Fragment) ? rasterStorage.MaxFragmentStorageBuffers
                                                                       : backend::ComputeLimits().MaxStorageBindings;
        const uint32 storageTextureLimit =
            stage == static_cast<uint32>(RasterVisibility::Fragment)  ? rasterStorage.MaxFragmentStorageTextures
            : stage == static_cast<uint32>(RasterVisibility::Compute) ? rasterStorage.MaxComputeStorageTextures
                                                                      : 0U;
        if (uniforms > capabilities.MaxUniformBuffersPerStage || sampled > capabilities.MaxSampledTexturesPerStage ||
            samplers > capabilities.MaxSamplersPerStage || storage > storageLimit ||
            storageTextures > storageTextureLimit ||
            (stage == static_cast<uint32>(RasterVisibility::Fragment) && hasStorageWrite == true &&
             rasterStorage.HasFragmentStorageWrites == false))
        {
            return RasterStatus::Unsupported;
        }
    }
    uint32 dynamicUniforms = 0;
    uint32 dynamicStorage = 0;
    uint32 textures = 0;
    for (usize entry = 0; entry < layout.Count; ++entry)
    {
        const RasterBinding& binding = layout.Entries[entry];
        if ((binding.Kind == RasterBindingKind::RayScene &&
             IsRaySceneProfileSupported(binding.RayProfile, backend::RayLimits()) == false) ||
            ((binding.Kind == RasterBindingKind::StorageRead || binding.Kind == RasterBindingKind::StorageReadWrite) &&
             binding.MinSize > backend::ComputeLimits().MaxStorageRange))
        {
            return RasterStatus::Unsupported;
        }
        if (binding.HasDynamicOffset == true)
        {
            if (binding.Kind == RasterBindingKind::UniformBuffer)
            {
                ++dynamicUniforms;
            }
            else
            {
                ++dynamicStorage;
            }
        }
        if (TextureBinding(binding.Kind) == true)
        {
            textures += binding.Count;
        }
        if ((binding.Count > 1 && TextureBinding(binding.Kind) == true &&
             binding.Count > capabilities.MaxTextureArrayElements) ||
            (binding.Count > 1 && BufferBinding(binding.Kind) == true &&
             capabilities.HasBufferDescriptorArrays == false) ||
            (binding.Count > 1 && binding.Kind == RasterBindingKind::Sampler &&
             capabilities.HasSamplerDescriptorArrays == false) ||
            (binding.IsRuntimeSized == true && capabilities.HasRuntimeTextureArrays == false) ||
            (binding.HasPartialBinding == true && capabilities.HasPartiallyBoundArrays == false) ||
            (binding.Indexing == RasterBindingIndexing::Uniform && capabilities.HasUniformTextureIndexing == false) ||
            (binding.Indexing == RasterBindingIndexing::NonUniform && capabilities.HasBindlessTextureIndexing == false))
        {
            return RasterStatus::Unsupported;
        }
        if (backend::Kind() == Backend::Metal &&
            (ViewBinding(binding.Kind) == true || binding.Kind == RasterBindingKind::Sampler))
        {
            const uint32 registerLimit = binding.Kind == RasterBindingKind::Sampler
                                             ? capabilities.MaxSamplersPerStage
                                             : capabilities.MaxTextureArrayElements;
            if (binding.Count > registerLimit || binding.Binding > registerLimit - binding.Count)
            {
                return RasterStatus::Unsupported;
            }
            for (usize previous = 0; previous < entry; ++previous)
            {
                const RasterBinding& other = layout.Entries[previous];
                if (((ViewBinding(binding.Kind) == true && ViewBinding(other.Kind) == true) ||
                     (binding.Kind == RasterBindingKind::Sampler && other.Kind == RasterBindingKind::Sampler)) &&
                    binding.Binding < other.Binding + other.Count && other.Binding < binding.Binding + binding.Count)
                {
                    return RasterStatus::InvalidDescription;
                }
            }
        }
    }
    if (dynamicUniforms > capabilities.MaxDynamicUniformBuffers ||
        dynamicStorage > capabilities.MaxDynamicStorageBuffers ||
        (capabilities.MaxTextureArrayElements > 1 && textures > capabilities.MaxTextureArrayElements))
    {
        return RasterStatus::Unsupported;
    }
    return RasterStatus::Ready;
}
bool CopyName(std::string_view name, char (&output)[64]) noexcept
{
    if (name.size() >= 64)
    {
        return false;
    }
    if (name.empty())
    {
        return true;
    }
    for (const char c : name)
    {
        if ((c < 'a' || c > 'z') && (c < 'A' || c > 'Z') && (c < '0' || c > '9') && c != '_')
        {
            return false;
        }
    }
    std::memcpy(output, name.data(), name.size());
    return true;
}
bool Fits(usize offset, usize size, usize total) noexcept
{
    return offset <= total && size <= total - offset;
}
RasterStatus ValidateBindingOffsets(const RasterSet& set, const RasterBindingOffsets& offsets) noexcept
{
    const RasterLayout& layout = set.Description;
    const RasterCapabilities raster = backend::RasterLimits();
    const ComputeCapabilities compute = backend::ComputeLimits();
    for (usize bindingNumber = 0; bindingNumber < RASTER_BINDING_COUNT; ++bindingNumber)
    {
        const uint32 offset = offsets.Bytes[bindingNumber];
        bool hasDynamicBinding = false;
        for (usize entry = 0; entry < layout.DescriptorCount; ++entry)
        {
            const RasterBinding& binding = layout.GetDescriptorBinding(entry);
            if (binding.Binding != bindingNumber || binding.HasDynamicOffset == false)
            {
                continue;
            }
            hasDynamicBinding = true;
            const usize alignment = binding.Kind == RasterBindingKind::UniformBuffer ? raster.UniformOffsetAlignment
                                                                                     : compute.StorageOffsetAlignment;
            usize effectiveOffset = 0;
            if (alignment == 0 || offset % alignment != 0 ||
                TryAdd(set.Offsets[entry], usize{offset}, effectiveOffset) == false ||
                Fits(effectiveOffset, set.Sizes[entry], At(RasterKind::Buffer, set.Slots[entry]).Buffer.Size) == false)
            {
                return RasterStatus::InvalidDescription;
            }
        }
        if (hasDynamicBinding == false && offset != 0)
        {
            return RasterStatus::InvalidDescription;
        }
    }
    return RasterStatus::Ready;
}
constexpr uint8 COLOR_DEFINED = 1, DEPTH_DEFINED = 2, STENCIL_DEFINED = 4;
bool AllDefined(const StorageArray<uint8>& states, uint8 aspect) noexcept
{
    if (states.GetSize() == 0)
    {
        return false;
    }
    for (auto state : states)
    {
        if ((state & aspect) == 0)
        {
            return false;
        }
    }
    return true;
}
usize SubresourceIndex(const TextureDescription& texture, uint32 mip, uint32 layer) noexcept
{
    return static_cast<usize>(mip) * texture.DepthOrLayers + layer;
}
bool ViewDefined(const Record& texture, const TextureViewDescription& view, const StorageArray<uint8>& states) noexcept
{
    if (texture.Texture.Attachment == false)
    {
        return true;
    }
    const uint8 aspect = view.Aspect == TextureAspect::Depth     ? DEPTH_DEFINED
                         : view.Aspect == TextureAspect::Stencil ? STENCIL_DEFINED
                                                                 : COLOR_DEFINED;
    for (uint32 mip = view.BaseMip; mip < view.BaseMip + view.MipCount; ++mip)
    {
        for (uint32 layer = view.BaseLayer; layer < view.BaseLayer + view.LayerCount; ++layer)
        {
            if ((states[SubresourceIndex(texture.Texture, mip, layer)] & aspect) == 0)
            {
                return false;
            }
        }
    }
    return true;
}
void FrameRetain(RasterKind kind, usize slot) noexcept
{
    auto& record = At(kind, slot);
    if (record.InFrame == false)
    {
        record.InFrame = true;
        record.FrameTextureUse = record.TextureUse;
        record.FrameColorDefined = record.ColorDefined;
        record.FrameDepthDefined = record.DepthDefined;
        record.FrameStencilDefined = record.StencilDefined;
        for (usize i = 0; i < record.AttachmentState.GetSize(); ++i)
        {
            record.FrameAttachmentState[i] = record.AttachmentState[i];
        }
        ++record.References;
    }
}
bool ShaderFits(const RasterShaderInfo& shader, const RasterLayout& layout) noexcept
{
    for (usize i = 0; i < shader.Layout.Count; ++i)
    {
        const auto& need = shader.Layout.Entries[i];
        // D3D12 encodes the structured element stride in the descriptor. A raw view has no
        // stride, but both sides still name the same record so ranges stay whole records.
        const bool hasExactStride =
            backend::Kind() == Backend::Direct3D12 &&
            (need.Kind == RasterBindingKind::StorageRead || need.Kind == RasterBindingKind::StorageReadWrite);
        bool found = false;
        const auto stage = shader.Stage == ShaderStage::Vertex ? 1U : shader.Stage == ShaderStage::Fragment ? 2U : 4U;
        for (usize j = 0; j < layout.Count; ++j)
        {
            const auto& entry = layout.Entries[j];
            if (entry.Binding == need.Binding && entry.Kind == need.Kind && entry.RayProfile == need.RayProfile &&
                entry.IsByteAddressed == need.IsByteAddressed &&
                (StorageTextureBinding(need.Kind) == false || entry.StorageFormat == need.StorageFormat) &&
                (hasExactStride == true ? entry.MinSize == need.MinSize : entry.MinSize >= need.MinSize) &&
                entry.IsRuntimeSized == need.IsRuntimeSized &&
                (need.IsRuntimeSized == true ? entry.Count >= need.Count : entry.Count == need.Count) &&
                static_cast<uint8>(entry.Indexing) >= static_cast<uint8>(need.Indexing) &&
                (static_cast<uint8>(entry.Visibility) & stage) != 0)
            {
                found = true;
            }
        }
        if (found == false)
        {
            return false;
        }
    }
    return true;
}
/// Reads index i of native-endian index bytes of the given width, mapping a 16-bit restart value to
/// RESTART_INDEX_MAXIMUM. Byte copies avoid alignment assumptions; index upload uses native-endian unsigned
/// integers, as do the selected native/browser graphics APIs.
LUDUS_INLINE uint32 ReadValidationIndex(const uint8* bytes, usize width, usize i) noexcept
{
    if (width == sizeof(uint16))
    {
        uint16 value = 0;
        std::memcpy(&value, bytes + i * width, width);
        return value == INDEX16_RESTART ? RESTART_INDEX_MAXIMUM : value;
    }
    uint32 value = 0;
    std::memcpy(&value, bytes + i * width, width);
    return value;
}
/// Returns whether width is the byte width of a 16-bit or 32-bit index.
LUDUS_INLINE bool IsIndexWidth(usize width) noexcept
{
    return width == sizeof(uint16) || width == sizeof(uint32);
}
/// Returns the number of validation blocks that cover count indices.
LUDUS_INLINE usize CountIndexBlocks(usize count) noexcept
{
    return (count + INDEX_MAXIMUM_BLOCK_INDICES - 1) / INDEX_MAXIMUM_BLOCK_INDICES;
}
/// Recomputes the maxima of blocks [firstBlock, endBlock) of an index record's bytes.
void FillIndexBlockMaxima(const StorageArray<uint8>& indices,
                          // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): bytes, then a half-open block range.
                          usize width,
                          usize firstBlock,
                          usize endBlock,
                          StorageArray<uint32>& inoutMaxima) noexcept
{
    const usize count = indices.GetSize() / width;
    for (usize block = firstBlock; block < endBlock; ++block)
    {
        const usize first = block * INDEX_MAXIMUM_BLOCK_INDICES;
        const usize end = math::Min(first + INDEX_MAXIMUM_BLOCK_INDICES, count);
        uint32 maximum = 0;
        for (usize i = first; i < end; ++i)
        {
            maximum = math::Max(maximum, ReadValidationIndex(indices.GetData(), width, i));
        }
        inoutMaxima[block] = maximum;
    }
}
/// Fills outMaxima with the per-block maxima of an index record's bytes. Returns false for a width other than
/// 2 or 4 bytes, or when host storage cannot hold the maxima; the caller then abandons the record.
bool BuildIndexBlockMaxima(const StorageArray<uint8>& indices, usize width, StorageArray<uint32>& outMaxima) noexcept
{
    if (IsIndexWidth(width) == false)
    {
        return false;
    }
    const usize blocks = CountIndexBlocks(indices.GetSize() / width);
    if (outMaxima.TryResize(blocks) == false)
    {
        return false;
    }
    FillIndexBlockMaxima(indices, width, 0, blocks, outMaxima);
    return true;
}
/// Refreshes the maxima of the blocks that cover `size` nonzero bytes from byte `offset` of an index record.
/// The range lies within the record, whose maxima BuildIndexBlockMaxima built.
void UpdateIndexBlockMaxima(const StorageArray<uint8>& indices,
                            usize width,
                            usize offset,
                            usize size,
                            StorageArray<uint32>& inoutMaxima) noexcept
{
    const usize blockBytes = INDEX_MAXIMUM_BLOCK_INDICES * width;
    FillIndexBlockMaxima(indices, width, offset / blockBytes, (offset + size - 1) / blockBytes + 1, inoutMaxima);
}
/// Returns the largest index (restart values as RESTART_INDEX_MAXIMUM) in [first, first + count) of an
/// index record whose maxima BuildIndexBlockMaxima built. Returns RESTART_INDEX_MAXIMUM, which no vertex count
/// admits, for an unsupported width, a range outside the record's indices or maxima that do not cover them.
uint32 ComputeIndexRangeMaximum(const StorageArray<uint8>& indices,
                                const StorageArray<uint32>& maxima,
                                usize width,
                                usize first,
                                usize count) noexcept
{
    if (IsIndexWidth(width) == false)
    {
        return RESTART_INDEX_MAXIMUM;
    }
    const usize indexCount = indices.GetSize() / width;
    if (first > indexCount || count > indexCount - first || maxima.GetSize() != CountIndexBlocks(indexCount))
    {
        return RESTART_INDEX_MAXIMUM;
    }
    const usize end = first + count;
    uint32 maximum = 0;
    usize i = first;
    for (; i < end && i % INDEX_MAXIMUM_BLOCK_INDICES != 0; ++i)
    {
        maximum = math::Max(maximum, ReadValidationIndex(indices.GetData(), width, i));
    }
    for (; end - i >= INDEX_MAXIMUM_BLOCK_INDICES; i += INDEX_MAXIMUM_BLOCK_INDICES)
    {
        maximum = math::Max(maximum, maxima[i / INDEX_MAXIMUM_BLOCK_INDICES]);
    }
    for (; i < end; ++i)
    {
        maximum = math::Max(maximum, ReadValidationIndex(indices.GetData(), width, i));
    }
    return maximum;
}
} // namespace
RasterStatus GetRasterCapabilities(DeviceHandle device, RasterCapabilities& output) noexcept
{
    const auto admission = Admission(device, false);
    if (admission == RasterStatus::InvalidHandle)
    {
        return admission;
    }
    output = admission == RasterStatus::Ready ? internal::CurrentDeviceProfile().Raster : RasterCapabilities{};
    return admission;
}
RasterStatus CreateBuffer(DeviceHandle device,
                          const BufferDescription& description,
                          ludus::foundation::BorrowedView<const uint8> bytes,
                          BufferHandle& outBuffer) noexcept
{
    const auto admission = Admission(device);
    if (admission != RasterStatus::Ready)
    {
        return admission;
    }
    const auto limits = backend::RasterLimits();
    if (bytes.IsValid() == false || description.Size == 0 || bytes.GetSize() != description.Size ||
        description.Size > limits.MaxBufferSize ||
        static_cast<uint8>(description.Role) > static_cast<uint8>(BufferRole::StorageIndirect))
    {
        return RasterStatus::InvalidDescription;
    }
    if (StorageRole(description.Role))
    {
        const auto compute = ComputeAdmission(device);
        if (compute != RasterStatus::Ready)
        {
            return compute;
        }
    }
    const usize alignment = description.Role == BufferRole::Index16   ? 2
                            : description.Role == BufferRole::Uniform ? 16
                                                                      : 4;
    if (description.Size % alignment != 0)
    {
        return RasterStatus::InvalidDescription;
    }
    return Publish(
        RasterKind::Buffer,
        outBuffer,
        [&](usize slot, Record& record) noexcept {
            record.Buffer = description;
            if (description.Role == BufferRole::Index16 || description.Role == BufferRole::Index32)
            {
                if (record.Indices.TryResize(bytes.GetSize()) == false)
                {
                    return StorageFailure();
                }
                std::memcpy(record.Indices.GetData(), bytes.GetDataOrNull(), bytes.GetSize());
                if (BuildIndexBlockMaxima(record.Indices, alignment, record.IndexBlockMaxima) == false)
                {
                    return StorageFailure();
                }
            }
            return backend::RasterCreateBuffer(slot, description, bytes, record.Request);
        },
        description.Size);
}
RasterStatus GetFormatCapabilities(DeviceHandle device, RasterFormat format, FormatCapabilities& output) noexcept
{
    if (static_cast<uint8>(format) > static_cast<uint8>(RasterFormat::Bc5RgUnorm))
    {
        return RasterStatus::InvalidDescription;
    }
    const auto admission = Admission(device, false);
    if (admission != RasterStatus::Ready)
    {
        if (admission != RasterStatus::InvalidHandle)
        {
            output = {};
        }
        return admission;
    }
    output = internal::CurrentDeviceProfile().Formats[static_cast<usize>(format)];
    return output.Uses.Sampled ? RasterStatus::Ready : RasterStatus::Unsupported;
}
RasterStatus CreateTexture(DeviceHandle device,
                           const TextureDescription& description,
                           const TextureUpload& upload,
                           TextureHandle& output) noexcept
{
    const RasterStatus admission = Admission(device);
    if (admission != RasterStatus::Ready)
    {
        return admission;
    }
    if (upload.Bytes.IsValid() == false || upload.Mips.IsValid() == false)
    {
        return RasterStatus::InvalidDescription;
    }
    const RasterCapabilities textureLimits = backend::RasterLimits();
    if (description.Width == 0 || description.Height == 0 || description.DepthOrLayers == 0 ||
        static_cast<uint8>(description.Dimension) > static_cast<uint8>(TextureDimension::D3) ||
        static_cast<uint8>(description.Format) > static_cast<uint8>(RasterFormat::Bc5RgUnorm) ||
        (description.Dimension == TextureDimension::D2 && description.DepthOrLayers != 1) ||
        (description.Dimension == TextureDimension::Cube &&
         (description.DepthOrLayers != 6 || description.Width != description.Height)) ||
        (description.Stencil && description.Attachment == false) ||
        (description.SampleCount != 1 && description.SampleCount != 4) ||
        (description.SampleCount != 1 &&
         (description.Attachment == false || description.Dimension != TextureDimension::D2 ||
          description.MipLevels != 1)) ||
        (description.Attachment &&
         (description.Dimension == TextureDimension::D3 || description.Format == RasterFormat::R8Unorm ||
          description.Format == RasterFormat::Rg8Unorm || CompressedTexture(description.Format))) ||
        (description.RetainCpuContent &&
         (description.Attachment || description.Dimension != TextureDimension::D2 ||
          description.Format == RasterFormat::Rgba16Float || CompressedTexture(description.Format))) ||
        (description.IsStorage == true &&
         (description.DeferredInitialization == true || description.RetainCpuContent == true ||
          description.Dimension != TextureDimension::D2 || description.SampleCount != 1 || description.MipLevels != 1 ||
          IsStorageTextureFormat(description.Format) == false ||
          (description.Attachment == true &&
           (description.Format != RasterFormat::Rgba8Unorm || description.Stencil == true)))))
    {
        return RasterStatus::InvalidDescription;
    }
    const FormatCapabilities format = internal::CurrentDeviceProfile().Formats[static_cast<usize>(description.Format)];
    if (description.IsStorage && format.Uses.Storage == false)
    {
        return RasterStatus::Unsupported;
    }
    const uint32 dimension = description.Attachment && description.Dimension == TextureDimension::Cube
                                 ? format.MaxAttachmentCubeDimension
                             : description.Attachment                          ? format.MaxAttachmentDimension2D
                             : description.Dimension == TextureDimension::Cube ? format.MaxCubeDimension
                             : description.Dimension == TextureDimension::D3   ? format.MaxDimension3D
                                                                               : format.MaxSampledDimension2D;
    if (format.Uses.Sampled == false || format.Uses.Filterable == false ||
        (description.Attachment && format.Uses.ColorAttachment == false) || description.Width > dimension ||
        description.Height > dimension || description.MipLevels > format.MaxMipLevels ||
        (description.Attachment && (description.MipLevels > format.MaxAttachmentMipLevels ||
                                    description.DepthOrLayers > format.MaxAttachmentLayers ||
                                    (format.SampleCounts & description.SampleCount) == 0 ||
                                    (description.Stencil && format.StencilAttachment == false))) ||
        (description.Dimension == TextureDimension::D2Array && description.DepthOrLayers > format.MaxArrayLayers) ||
        (description.Dimension == TextureDimension::D3 && description.DepthOrLayers > dimension))
    {
        return RasterStatus::Unsupported;
    }
    if (CompressedTexture(description.Format) == true && format.HasUnalignedBlockExtents == false &&
        (description.Width % 4 != 0 || description.Height % 4 != 0))
    {
        return RasterStatus::Unsupported;
    }
    uint32 levels = 1;
    const uint32 largest2D = description.Width > description.Height ? description.Width : description.Height;
    const uint32 largest = description.Dimension == TextureDimension::D3 && description.DepthOrLayers > largest2D
                               ? description.DepthOrLayers
                               : largest2D;
    for (uint32 extent = largest; extent > 1; extent /= 2)
    {
        ++levels;
    }
    if (description.MipLevels == 0 || description.MipLevels > levels || description.MipLevels > 16)
    {
        return RasterStatus::InvalidDescription;
    }
    uint64 storageBytes = 0;
    uint32 storageWidth = description.Width;
    uint32 storageHeight = description.Height;
    const uint64 storageChannels = TextureBlockBytes(description.Format);
    for (uint32 mip = 0; mip < description.MipLevels; ++mip)
    {
        uint64 pixels = 0;
        uint64 bytes = 0;
        if (foundation::TryMultiply(uint64{TextureBlockRows(description.Format, storageWidth)},
                                    uint64{TextureBlockRows(description.Format, storageHeight)},
                                    pixels) == false ||
            foundation::TryMultiply(pixels, uint64{TextureSlices(description, mip)}, pixels) == false ||
            foundation::TryMultiply(pixels, storageChannels * description.SampleCount, bytes) == false ||
            foundation::TryAdd(storageBytes, bytes, storageBytes) == false)
        {
            return RasterStatus::InvalidDescription;
        }
        if (description.Attachment)
        {
            if (backend::Kind() == Backend::WebGL2 &&
                (foundation::TryMultiply(pixels, storageChannels, bytes) == false ||
                 foundation::TryAdd(storageBytes, bytes, storageBytes) == false))
            {
                return RasterStatus::InvalidDescription;
            }
            if (foundation::TryMultiply(pixels,
                                        uint64{description.Stencil ? 8U : 4U} * description.SampleCount,
                                        bytes) == false ||
                foundation::TryAdd(storageBytes, bytes, storageBytes) == false)
            {
                return RasterStatus::InvalidDescription;
            }
        }
        storageWidth = storageWidth > 1 ? storageWidth / 2 : 1;
        storageHeight = storageHeight > 1 ? storageHeight / 2 : 1;
    }
    if (description.DeferredInitialization &&
        (description.Attachment || description.RetainCpuContent || description.Format != RasterFormat::Rgba8Unorm ||
         description.Dimension != TextureDimension::D2))
    {
        return RasterStatus::InvalidDescription;
    }
    if (description.Attachment || description.DeferredInitialization)
    {
        if (upload.Bytes.IsEmpty() == false || upload.RowPitch != 0 || upload.Mips.IsEmpty() == false)
        {
            return RasterStatus::InvalidDescription;
        }
        return Publish(
            RasterKind::Texture,
            output,
            [&](usize slot, Record& record) noexcept {
                record.Texture = description;
                if (description.Attachment &&
                    (record.AttachmentState.TryResize(static_cast<usize>(description.MipLevels) *
                                                      description.DepthOrLayers) == false ||
                     record.FrameAttachmentState.TryResize(record.AttachmentState.GetSize()) == false))
                {
                    return StorageFailure();
                }
                return backend::RasterCreateTexture(slot, description, upload, record.Request);
            },
            storageBytes);
    }
    if ((upload.Mips.IsEmpty() == true && description.MipLevels != 1) ||
        (upload.Mips.IsEmpty() == false && (upload.Mips.GetSize() != description.MipLevels || upload.RowPitch != 0)))
    {
        return RasterStatus::InvalidDescription;
    }
    usize occupied = 0;
    uint32 width = description.Width;
    uint32 height = description.Height;
    const usize channels = TextureBlockBytes(description.Format);
    for (usize level = 0; level < description.MipLevels; ++level)
    {
        const usize pitch = upload.Mips.IsEmpty() == true ? upload.RowPitch : upload.Mips[level].RowPitch;
        const usize offset = upload.Mips.IsEmpty() == true ? usize{0} : upload.Mips[level].Offset;
        const usize rows = TextureBlockRows(description.Format, height);
        const usize slices = TextureSlices(description, static_cast<uint32>(level));
        if (pitch < static_cast<usize>(TextureBlockRows(description.Format, width)) * channels ||
            pitch % (channels > TEXTURE_UPLOAD_PITCH_ALIGNMENT_BYTES ? channels
                                                                     : TEXTURE_UPLOAD_PITCH_ALIGNMENT_BYTES) !=
                0 ||
            offset != occupied || occupied > upload.Bytes.GetSize() ||
            pitch > (upload.Bytes.GetSize() - occupied) / rows / slices)
        {
            return RasterStatus::InvalidDescription;
        }
        occupied += pitch * rows * slices;
        width = width > 1 ? width / 2 : 1;
        height = height > 1 ? height / 2 : 1;
    }
    if (upload.Bytes.GetDataOrNull() == nullptr || occupied != upload.Bytes.GetSize() ||
        occupied > textureLimits.MaxTextureUploadBytes)
    {
        return RasterStatus::InvalidDescription;
    }
    return Publish(
        RasterKind::Texture,
        output,
        [&](usize slot, Record& record) noexcept {
            record.Texture = description;
            if (description.RetainCpuContent)
            {
                if (ReserveHostStorage(sizeof(CpuTextureRecord)) == false)
                {
                    return StorageFailure();
                }
                record.AuxiliaryHostBytes = sizeof(CpuTextureRecord);
                CpuTextureRecord* copy = new (std::nothrow) CpuTextureRecord;
                if (copy == nullptr)
                {
                    return RasterStatus::OutOfMemory;
                }
                record.CpuTexture.Reset(copy);
                if (copy->Bytes.TryResize(upload.Bytes.GetSize()) == false)
                {
                    return StorageFailure();
                }
                std::memcpy(copy->Bytes.GetData(), upload.Bytes.GetDataOrNull(), upload.Bytes.GetSize());
                for (usize level = 0; level < description.MipLevels; ++level)
                {
                    copy->Mips[level] =
                        upload.Mips.IsEmpty() == true ? TextureMipUpload{0, upload.RowPitch} : upload.Mips[level];
                }
            }
            record.ColorDefined = true;
            record.InitializedMips = (uint32{1} << description.MipLevels) - 1;
            record.TextureUse = RasterTextureUse::SampledBoth;
            return backend::RasterCreateTexture(slot, description, upload, record.Request);
        },
        storageBytes);
}
bool IsNull(TextureHandle handle) noexcept
{
    return RasterAccess::Owner(handle) == 0;
}
RasterStatus GetBufferDescription(DeviceHandle device, BufferHandle handle, BufferDescription& outDescription) noexcept
{
    const RasterStatus admission = Admission(device, false);
    if (admission != RasterStatus::Ready)
    {
        return admission;
    }
    const Record* recordOrNull = Resolve(handle, RasterKind::Buffer);
    if (recordOrNull == nullptr)
    {
        return RasterStatus::InvalidHandle;
    }
    if (recordOrNull->Status != RasterStatus::Ready)
    {
        return recordOrNull->Status == RasterStatus::Pending ? RasterStatus::NotReady : recordOrNull->Status;
    }
    outDescription = recordOrNull->Buffer;
    return RasterStatus::Ready;
}
RasterStatus GetTextureDescription(DeviceHandle device, TextureHandle handle, TextureDescription& output) noexcept
{
    const auto admission = Admission(device, false);
    if (admission != RasterStatus::Ready)
    {
        return admission;
    }
    const auto* record = Resolve(handle, RasterKind::Texture);
    if (record == nullptr)
    {
        return RasterStatus::InvalidHandle;
    }
    if (record->Status != RasterStatus::Ready)
    {
        return record->Status == RasterStatus::Pending ? RasterStatus::NotReady : record->Status;
    }
    output = record->Texture;
    return RasterStatus::Ready;
}
RasterStatus CreateTextureView(DeviceHandle device, TextureHandle texture, TextureViewHandle& output) noexcept
{
    const auto admission = Admission(device);
    if (admission != RasterStatus::Ready)
    {
        return admission;
    }
    const auto* source = Resolve(texture, RasterKind::Texture);
    if (source == nullptr)
    {
        return RasterStatus::InvalidHandle;
    }
    TextureViewDescription view;
    view.Dimension = source->Texture.Dimension;
    return CreateTextureView(device, texture, view, output);
}
RasterStatus CreateTextureView(DeviceHandle device,
                               TextureHandle texture,
                               const TextureViewDescription& description,
                               TextureViewHandle& output) noexcept
{
    const auto admission = Admission(device);
    if (admission != RasterStatus::Ready)
    {
        return admission;
    }
    const auto* source = Resolve(texture, RasterKind::Texture);
    if (source == nullptr)
    {
        return RasterStatus::InvalidHandle;
    }
    if (source->Status != RasterStatus::Ready)
    {
        return source->Status == RasterStatus::Pending ? RasterStatus::NotReady : source->Status;
    }
    if (static_cast<uint8>(description.Aspect) > static_cast<uint8>(TextureAspect::Stencil))
    {
        return RasterStatus::InvalidDescription;
    }
    if ((description.Attachment &&
         (source->Texture.Attachment == false || description.Aspect != TextureAspect::Color)) ||
        (description.Attachment == false && source->Texture.SampleCount != 1) ||
        (description.IsStorage &&
         (source->Texture.IsStorage == false || description.Attachment || description.Aspect != TextureAspect::Color ||
          description.Dimension != TextureDimension::D2)))
    {
        return RasterStatus::InvalidDescription;
    }
    if (description.Aspect != TextureAspect::Color &&
        (source->Texture.Attachment == false ||
         (description.Aspect == TextureAspect::Stencil && source->Texture.Stencil == false)))
    {
        return RasterStatus::InvalidDescription;
    }
    const auto& allocation = source->Texture;
    auto view = description;
    const uint32 layers = allocation.Dimension == TextureDimension::D3 ? 1U : allocation.DepthOrLayers;
    if (view.BaseMip >= allocation.MipLevels || view.BaseLayer >= layers ||
        static_cast<uint8>(view.Dimension) > static_cast<uint8>(TextureDimension::D3))
    {
        return RasterStatus::InvalidDescription;
    }
    if (view.MipCount == 0)
    {
        view.MipCount = allocation.MipLevels - view.BaseMip;
    }
    if (view.LayerCount == 0)
    {
        view.LayerCount = layers - view.BaseLayer;
    }
    const bool compatibleDimension = view.Dimension == allocation.Dimension ||
                                     (view.Dimension == TextureDimension::D2 &&
                                      allocation.Dimension != TextureDimension::D3 && view.LayerCount == 1);
    if (view.MipCount > allocation.MipLevels - view.BaseMip || view.LayerCount > layers - view.BaseLayer ||
        compatibleDimension == false ||
        (view.Dimension == TextureDimension::Cube && (view.BaseLayer != 0 || view.LayerCount != 6)))
    {
        return RasterStatus::InvalidDescription;
    }
    const bool partial = view.BaseMip != 0 || view.MipCount != allocation.MipLevels || view.BaseLayer != 0 ||
                         view.LayerCount != layers || view.Dimension != allocation.Dimension;
    const auto caps = internal::CurrentDeviceProfile().Formats[static_cast<usize>(allocation.Format)];
    if ((view.Attachment && (caps.AttachmentViews == false || view.Dimension != TextureDimension::D2 ||
                             view.MipCount != 1 || view.LayerCount != 1)) ||
        (view.Aspect == TextureAspect::Depth &&
         (caps.DepthSampled == false || view.Dimension != TextureDimension::D2 || view.LayerCount != 1)) ||
        (view.Aspect == TextureAspect::Stencil &&
         (caps.StencilSampled == false || view.Dimension != TextureDimension::D2 || view.LayerCount != 1)) ||
        (partial && view.Attachment == false && caps.PartialViews == false))
    {
        return RasterStatus::Unsupported;
    }
    const uint32 initialized = ((uint32{1} << view.MipCount) - 1) << view.BaseMip;
    if (allocation.Attachment == false && (source->InitializedMips & initialized) != initialized)
    {
        return RasterStatus::InvalidState;
    }
    // GLES has no native texture views: its partial views copy a sampled snapshot.
    // Mutation exclusion retains the source; logical copy storage is budgeted here.
    uint64 bytes = 0;
    if (backend::Kind() == Backend::WebGL2 && partial && view.Attachment == false)
    {
        for (uint32 mip = view.BaseMip; mip < view.BaseMip + view.MipCount; ++mip)
        {
            const uint64 pixels =
                uint64{TextureMipExtent(allocation.Width, mip)} * TextureMipExtent(allocation.Height, mip);
            const uint64 slices =
                allocation.Dimension == TextureDimension::D3 ? TextureSlices(allocation, mip) : view.LayerCount;
            bytes += pixels * slices * TextureBlockBytes(allocation.Format);
        }
    }
    return Publish(
        RasterKind::View,
        output,
        [&](usize slot, Record& record) noexcept {
            record.TextureSlot = RasterAccess::Slot(texture);
            record.View = view;
            return backend::RasterCreateView(slot, {record.TextureSlot, view}, record.Request);
        },
        bytes);
}
RasterStatus CreateSampler(DeviceHandle device, const SamplerDescription& description, SamplerHandle& output) noexcept
{
    const auto admission = Admission(device);
    if (admission != RasterStatus::Ready)
    {
        return admission;
    }
    // Positive range predicates reject NaN as well as infinities without a math dependency.
    const bool validLod = description.MinLod >= 0 && description.MinLod <= 15 &&
                          description.MaxLod >= description.MinLod && description.MaxLod <= 15;
    if (static_cast<uint8>(description.Filter) > 1 || static_cast<uint8>(description.U) > 1 ||
        static_cast<uint8>(description.V) > 1 || static_cast<uint8>(description.W) > 1 ||
        static_cast<uint8>(description.MipFilter) > 2 || validLod == false ||
        (description.MipFilter == RasterMipFilter::None && description.MinLod != 0))
    {
        return RasterStatus::InvalidDescription;
    }
    return Publish(RasterKind::Sampler, output, [&](usize slot, Record& record) noexcept {
        return backend::RasterCreateSampler(slot, description, record.Request);
    });
}
RasterStatus
CreateRasterShader(DeviceHandle device, const RasterShaderDescription& description, RasterShaderHandle& output) noexcept
{
    const auto admission = Admission(device);
    if (admission != RasterStatus::Ready)
    {
        return admission;
    }
    if (description.Artifact.Spirv.IsValid() == false || description.Artifact.Dxil.IsValid() == false ||
        description.Artifact.MetalLibrary.IsValid() == false || description.Inputs.IsValid() == false ||
        description.Bindings.IsValid() == false || description.UniformMembers.IsValid() == false)
    {
        return RasterStatus::InvalidDescription;
    }
    RasterShaderInfo info;
    if (MakeGpuDebugName(description.Artifact.DebugName, info.DebugName) == false)
    {
        return RasterStatus::InvalidDescription;
    }
    info.ShouldPrepareAsynchronously = description.ShouldPrepareAsynchronously;
    info.ShouldUseMetalDefaultOptimization = description.ShouldUseMetalDefaultOptimization;
    info.Stage = description.Artifact.Stage;
    info.HasNativeRayStages = description.Artifact.HasNativeRayStages;
    if (info.HasNativeRayStages == true && (info.Stage != ShaderStage::Compute || backend::Kind() != Backend::Metal ||
                                            backend::RayLimits().RayPipelines == false))
    {
        return RasterStatus::Unsupported;
    }
    if ((info.Stage != ShaderStage::Vertex && info.Stage != ShaderStage::Fragment &&
         info.Stage != ShaderStage::Compute) ||
        CopyLayout(description.Bindings, info.Layout) == false)
    {
        return RasterStatus::InvalidDescription;
    }
    for (usize binding = 0; binding < info.Layout.Count; ++binding)
    {
        if (info.HasNativeRayStages == true &&
            info.Layout.Entries[binding].RayProfile != RaySceneProfile::StaticTriangles)
        {
            return RasterStatus::Unsupported;
        }
        if (description.HasVerifiedArrayBounds == false &&
            (info.Layout.Entries[binding].Count > 1 || info.Layout.Entries[binding].IsRuntimeSized == true))
        {
            return RasterStatus::InvalidDescription;
        }
    }
    const RasterStatus bindingStatus = ValidateLayoutCapabilities(info.Layout);
    if (bindingStatus != RasterStatus::Ready)
    {
        return bindingStatus;
    }
    if (info.Stage == ShaderStage::Compute)
    {
        const auto compute = ComputeAdmission(device);
        if (compute != RasterStatus::Ready)
        {
            return compute;
        }
        const auto limits = backend::ComputeLimits();
        uint32 product = 1;
        for (usize i = 0; i < 3; ++i)
        {
            const auto size = description.WorkgroupSize[i];
            if (size == 0 || size > limits.MaxWorkgroupSize[i] || size > limits.MaxWorkgroupInvocations / product)
            {
                return RasterStatus::InvalidDescription;
            }
            product *= size;
            info.WorkgroupSize[i] = size;
        }
    }
    for (const auto& binding : description.Bindings)
    {
        if (static_cast<uint8>(binding.Visibility) != (info.Stage == ShaderStage::Compute  ? 4
                                                       : info.Stage == ShaderStage::Vertex ? 1
                                                                                           : 2) &&
            (info.Stage == ShaderStage::Compute || binding.Visibility != RasterVisibility::Both))
        {
            return RasterStatus::InvalidDescription;
        }
    }
    if (description.UniformMembers.GetSize() > MAX_UNIFORM_MEMBERS)
    {
        return RasterStatus::InvalidDescription;
    }
    for (usize i = 0; i < description.UniformMembers.GetSize(); ++i)
    {
        const auto& member = description.UniformMembers[i];
        char name[64]{};
        bool valid = false;
        for (const auto& binding : description.Bindings)
        {
            valid |= binding.Binding == member.Binding && binding.Kind == RasterBindingKind::UniformBuffer &&
                     member.Offset < binding.MinSize;
        }
        if (valid == false || member.Offset % UNIFORM_MEMBER_ALIGNMENT_BYTES != 0 || member.Name.empty() ||
            CopyName(member.Name, name) == false ||
            static_cast<uint8>(member.Shape) > static_cast<uint8>(RasterUniformShape::Float4x4Array))
        {
            return RasterStatus::InvalidDescription;
        }
        for (usize j = 0; j < i; ++j)
        {
            const auto& previous = description.UniformMembers[j];
            if (previous.Binding == member.Binding &&
                (previous.Name == member.Name || previous.Offset == member.Offset))
            {
                return RasterStatus::InvalidDescription;
            }
        }
    }
    if (description.Inputs.GetSize() > backend::RasterLimits().MaxVertexAttributes ||
        (info.Stage != ShaderStage::Vertex && description.Inputs.IsEmpty() == false))
    {
        return RasterStatus::InvalidDescription;
    }
    info.InputCount = description.Inputs.GetSize();
    for (usize i = 0; i < info.InputCount; ++i)
    {
        const auto& input = description.Inputs[i];
        if (input.Location >= backend::RasterLimits().MaxVertexAttributes || static_cast<uint8>(input.Format) > 2)
        {
            return RasterStatus::InvalidDescription;
        }
        for (usize j = 0; j < i; ++j)
        {
            if (info.Inputs[j].Location == input.Location)
            {
                return RasterStatus::InvalidDescription;
            }
        }
        info.Inputs[i] = input;
    }
    const auto& artifact = description.Artifact;
    const StartupInfo startup = internal::GetStartup();
    const Backend backendKind = startup.SelectedBackend;
    if (backendKind == Backend::WebGL2)
    {
        // Browser artifacts carry both targets. Only WebGL consumes combined names and dummy sampler
        // indices. A WGSL textureLoad has no paired sampler and may have a longer GLSL-only name.
        for (usize i = 0; i < RASTER_BINDING_COUNT; ++i)
        {
            bool isLoadOnly = false;
            for (usize b = 0; b < info.Layout.Count; ++b)
            {
                if (info.Layout.Entries[b].Binding == i)
                {
                    isLoadOnly = info.Layout.Entries[b].Kind == RasterBindingKind::TextureDepth2D ||
                                 info.Layout.Entries[b].Kind == RasterBindingKind::TextureStencil2D;
                    break;
                }
            }
            if (CopyName(description.UniformBlocks[i], info.UniformBlocks[i]) == false ||
                CopyName(description.TextureNames[i], info.TextureNames[i]) == false ||
                (description.TextureSamplers[i] >= RASTER_BINDING_COUNT &&
                 (isLoadOnly == false || description.TextureSamplers[i] != ~uint32{0})))
            {
                return RasterStatus::InvalidDescription;
            }
            info.TextureSamplers[i] = description.TextureSamplers[i];
        }
        for (usize i = 0; i < info.Layout.Count; ++i)
        {
            const auto& binding = info.Layout.Entries[i];
            if (TextureBinding(binding.Kind) == false)
            {
                continue;
            }
            bool samplerFound = false;
            for (usize j = 0; j < info.Layout.Count; ++j)
            {
                const auto& candidate = info.Layout.Entries[j];
                samplerFound |= candidate.Kind == RasterBindingKind::Sampler &&
                                candidate.Binding == info.TextureSamplers[binding.Binding];
            }
            if (samplerFound == false)
            {
                return RasterStatus::InvalidDescription;
            }
        }
    }
    const std::string_view entry = backendKind == Backend::Metal        ? artifact.MslEntry
                                   : backendKind == Backend::WebGPU     ? artifact.WgslEntry
                                   : backendKind == Backend::WebGL2     ? artifact.GlslEsEntry
                                   : backendKind == Backend::Direct3D12 ? artifact.DxilEntry
                                                                        : artifact.SpirvEntry;
    char name[64]{};
    if (entry.empty() || CopyName(entry, name) == false ||
        (backendKind == Backend::Metal && artifact.Msl.empty() == true && artifact.MetalLibrary.IsEmpty() == true) ||
        (backendKind == Backend::WebGPU && artifact.Wgsl.empty() == true) ||
        (backendKind == Backend::WebGL2 && artifact.GlslEs.empty() == true))
    {
        return RasterStatus::InvalidDescription;
    }
    const RasterStatus features = internal::CheckShaderFeatures(artifact, startup);
    if (features != RasterStatus::Ready)
    {
        return features;
    }
    return Publish(RasterKind::Shader, output, [&](usize slot, Record& record) noexcept {
        record.Shader = info;
        return backend::RasterCreateShader(slot, artifact, info, record.Request);
    });
}
RasterStatus CreateBindingLayout(DeviceHandle device,
                                 ludus::foundation::BorrowedView<const RasterBinding> entries,
                                 BindingLayoutHandle& outLayout) noexcept
{
    const auto admission = Admission(device);
    if (admission != RasterStatus::Ready)
    {
        return admission;
    }
    RasterLayout layout;
    if (CopyLayout(entries, layout) == false)
    {
        return RasterStatus::InvalidDescription;
    }
    const RasterStatus bindingStatus = ValidateLayoutCapabilities(layout);
    if (bindingStatus != RasterStatus::Ready)
    {
        return bindingStatus;
    }
    return Publish(RasterKind::Layout, outLayout, [&](usize slot, Record& outRecord) noexcept {
        outRecord.Layout = layout;
        return backend::RasterCreateLayout(slot, layout, outRecord.Request);
    });
}
namespace
{
uint64 CountBindingDescriptors() noexcept
{
    uint64 count = 0;
    for (const Record& record : GetRasterState().Records[static_cast<usize>(RasterKind::Set)])
    {
        if (record.Owner != 0)
        {
            count += record.Set.Description.DescriptorCount;
        }
    }
    return count;
}
} // namespace
namespace
{
RasterStatus CreateBindingSnapshot(DeviceHandle device,
                                   BindingLayoutHandle handle,
                                   ludus::foundation::BorrowedView<const RasterBindingResource> entries,
                                   uint32 runtimeCount,
                                   BindingSetHandle& outSet) noexcept
{
    const auto admission = Admission(device);
    if (admission != RasterStatus::Ready)
    {
        return admission;
    }
    if (entries.IsValid() == false)
    {
        return RasterStatus::InvalidDescription;
    }
    const Record* layoutRecordOrNull = Resolve(handle, RasterKind::Layout);
    if (layoutRecordOrNull == nullptr)
    {
        return RasterStatus::InvalidHandle;
    }
    if (layoutRecordOrNull->Status != RasterStatus::Ready)
    {
        return layoutRecordOrNull->Status == RasterStatus::Pending ? RasterStatus::NotReady
                                                                   : layoutRecordOrNull->Status;
    }
    RasterLayout layout = layoutRecordOrNull->Layout;
    bool hasRuntimeBinding = false;
    for (usize entry = 0; entry < layout.Count; ++entry)
    {
        RasterBinding& binding = layout.Entries[entry];
        if (binding.IsRuntimeSized == true)
        {
            hasRuntimeBinding = true;
            if (runtimeCount != 0)
            {
                if (runtimeCount > binding.Count)
                {
                    return RasterStatus::InvalidDescription;
                }
                layout.DescriptorCount -= binding.Count - runtimeCount;
                binding.Count = runtimeCount;
            }
        }
    }
    if ((runtimeCount != 0 && hasRuntimeBinding == false) || entries.GetSize() > layout.DescriptorCount)
    {
        return RasterStatus::InvalidDescription;
    }
    for (usize entry = 0; entry < entries.GetSize(); ++entry)
    {
        if (hasRuntimeBinding == true && entries[entry].Binding == RUNTIME_BINDING_LENGTH_SLOT)
        {
            return RasterStatus::InvalidDescription;
        }
        bool hasLocation = false;
        for (usize binding = 0; binding < layout.Count; ++binding)
        {
            hasLocation = hasLocation == true || (entries[entry].Binding == layout.Entries[binding].Binding &&
                                                  entries[entry].ArrayElement < layout.Entries[binding].Count);
        }
        if (hasLocation == false)
        {
            return RasterStatus::InvalidDescription;
        }
        for (usize previous = 0; previous < entry; ++previous)
        {
            if (entries[entry].Binding == entries[previous].Binding &&
                entries[entry].ArrayElement == entries[previous].ArrayElement)
            {
                return RasterStatus::InvalidDescription;
            }
        }
    }
    Collect();
    const uint64 descriptorCount = CountBindingDescriptors();
    const uint64 descriptorLimit = CurrentStorageLimits().BindingDescriptors;
    if (descriptorCount > descriptorLimit || layout.DescriptorCount > descriptorLimit - descriptorCount)
    {
        return RasterStatus::CapacityExceeded;
    }
    RasterSet set;
    if (set.TryResize(layout.DescriptorCount) == false)
    {
        return StorageFailure();
    }
    set.Layout = RasterAccess::Slot(handle);
    set.Description = layout;
    const RasterCapabilities limits = backend::RasterLimits();
    usize lengthDescriptor = RASTER_INVALID;
    uint32 allocatedRuntimeCount = 0;
    for (usize binding = 0; binding < layout.Count; ++binding)
    {
        if (layout.Entries[binding].IsRuntimeSized == true)
        {
            allocatedRuntimeCount = layout.Entries[binding].Count;
        }
    }
    for (usize i = 0; i < layout.DescriptorCount; ++i)
    {
        if (hasRuntimeBinding == true && layout.GetDescriptorBinding(i).Binding == RUNTIME_BINDING_LENGTH_SLOT)
        {
            lengthDescriptor = i;
            set.IsPopulated[i] = true;
            set.Offsets[i] = 0;
            set.Sizes[i] = RUNTIME_BINDING_LENGTH_BYTES;
            continue;
        }
        const RasterBindingResource* entryOrNull = nullptr;
        for (const auto& candidate : entries)
        {
            if (candidate.Binding != layout.GetDescriptorBinding(i).Binding ||
                candidate.ArrayElement != layout.GetArrayElement(i))
            {
                continue;
            }
            if (entryOrNull != nullptr)
            {
                return RasterStatus::InvalidDescription;
            }
            entryOrNull = &candidate;
        }
        set.IsPopulated[i] = entryOrNull != nullptr;
        if (entryOrNull == nullptr && layout.GetDescriptorBinding(i).HasPartialBinding == true)
        {
            for (const RasterBindingResource& candidate : entries)
            {
                if (candidate.Binding == layout.GetDescriptorBinding(i).Binding && candidate.ArrayElement == 0)
                {
                    entryOrNull = &candidate;
                }
            }
        }
        if (entryOrNull == nullptr)
        {
            return RasterStatus::InvalidDescription;
        }
        const RasterBindingKind kind = layout.GetDescriptorBinding(i).Kind;
        const Record* resourceOrNull = BufferBinding(kind) ? Resolve(entryOrNull->Buffer, RasterKind::Buffer)
                                       : ViewBinding(kind) ? Resolve(entryOrNull->Texture, RasterKind::View)
                                       : kind == RasterBindingKind::RayScene
                                           ? Resolve(entryOrNull->Scene, RasterKind::RayScene)
                                           : Resolve(entryOrNull->Sampler, RasterKind::Sampler);
        if (resourceOrNull == nullptr)
        {
            return RasterStatus::InvalidHandle;
        }
        if (resourceOrNull->Status != RasterStatus::Ready)
        {
            return resourceOrNull->Status == RasterStatus::Pending ? RasterStatus::NotReady : resourceOrNull->Status;
        }
        const RasterBindingKind textureType = resourceOrNull->View.Aspect == TextureAspect::Depth
                                                  ? RasterBindingKind::TextureDepth2D
                                              : resourceOrNull->View.Aspect == TextureAspect::Stencil
                                                  ? RasterBindingKind::TextureStencil2D
                                                  : TextureBindingType(resourceOrNull->View.Dimension);
        if (TextureBinding(kind) == true &&
            (resourceOrNull->View.Attachment == true || resourceOrNull->View.IsStorage == true || textureType != kind))
        {
            return RasterStatus::InvalidDescription;
        }
        if (StorageTextureBinding(kind) == true &&
            (resourceOrNull->View.IsStorage == false ||
             At(RasterKind::Texture, resourceOrNull->TextureSlot).Texture.Format !=
                 layout.GetDescriptorBinding(i).StorageFormat))
        {
            return RasterStatus::InvalidDescription;
        }
        if (kind == RasterBindingKind::RayScene &&
            (entryOrNull->Offset != 0 || entryOrNull->Size != 0 ||
             resourceOrNull->Ray->Profile != layout.GetDescriptorBinding(i).RayProfile))
        {
            return RasterStatus::InvalidDescription;
        }
        if (kind == RasterBindingKind::UniformBuffer &&
            (resourceOrNull->Buffer.Role != BufferRole::Uniform || limits.UniformOffsetAlignment == 0 ||
             entryOrNull->Offset % limits.UniformOffsetAlignment != 0 || entryOrNull->Size % 16 != 0 ||
             entryOrNull->Size < layout.GetDescriptorBinding(i).MinSize || entryOrNull->Size > limits.MaxUniformRange ||
             Fits(entryOrNull->Offset, entryOrNull->Size, resourceOrNull->Buffer.Size) == false))
        {
            return RasterStatus::InvalidDescription;
        }
        if (kind == RasterBindingKind::StorageRead || kind == RasterBindingKind::StorageReadWrite)
        {
            const auto compute = backend::ComputeLimits();
            if (StorageRole(resourceOrNull->Buffer.Role) == false || compute.StorageOffsetAlignment == 0 ||
                entryOrNull->Offset % compute.StorageOffsetAlignment != 0 || entryOrNull->Size % 4 != 0 ||
                entryOrNull->Size < layout.GetDescriptorBinding(i).MinSize ||
                entryOrNull->Size > compute.MaxStorageRange ||
                Fits(entryOrNull->Offset, entryOrNull->Size, resourceOrNull->Buffer.Size) == false)
            {
                return RasterStatus::InvalidDescription;
            }
        }
        set.Slots[i] = BufferBinding(kind)                   ? RasterAccess::Slot(entryOrNull->Buffer)
                       : ViewBinding(kind)                   ? RasterAccess::Slot(entryOrNull->Texture)
                       : kind == RasterBindingKind::RayScene ? RasterAccess::Slot(entryOrNull->Scene)
                                                             : RasterAccess::Slot(entryOrNull->Sampler);
        set.Offsets[i] = entryOrNull->Offset;
        set.Sizes[i] = entryOrNull->Size;
    }
    BufferHandle lengthBuffer;
    if (lengthDescriptor != RASTER_INVALID)
    {
        const StaticArray<uint32, RUNTIME_BINDING_LENGTH_WORDS> length{allocatedRuntimeCount, 0, 0, 0};
        const RasterStatus lengthStatus =
            CreateBuffer(device,
                         { .Role = BufferRole::Uniform, .Size = RUNTIME_BINDING_LENGTH_BYTES },
                         {reinterpret_cast<const uint8*>(length.GetData()), RUNTIME_BINDING_LENGTH_BYTES},
                         lengthBuffer);
        if (lengthStatus != RasterStatus::Ready)
        {
            if (RasterAccess::Owner(lengthBuffer) != 0)
            {
                (void)Destroy(device, lengthBuffer);
            }
            return lengthStatus == RasterStatus::Pending ? RasterStatus::NotReady : lengthStatus;
        }
        set.Slots[lengthDescriptor] = RasterAccess::Slot(lengthBuffer);
    }
    const RasterStatus result = Publish(RasterKind::Set, outSet, [&](usize slot, Record& inoutRecord) noexcept {
        inoutRecord.Set = Move(set);
        return backend::RasterCreateSet(slot, layout, inoutRecord.Set, inoutRecord.Request);
    });
    if (RasterAccess::Owner(lengthBuffer) != 0)
    {
        // The accepted snapshot owns the buffer through Dependencies; on failure
        // this releases the temporary buffer. No public metadata handle escapes.
        (void)Destroy(device, lengthBuffer);
    }
    return result;
}
} // namespace
RasterStatus CreateBindingSet(DeviceHandle device,
                              BindingLayoutHandle layout,
                              ludus::foundation::BorrowedView<const RasterBindingResource> entries,
                              BindingSetHandle& outSet) noexcept
{
    return CreateBindingSnapshot(device, layout, entries, 0, outSet);
}
RasterStatus CreateRuntimeBindingSet(DeviceHandle device,
                                     BindingLayoutHandle layout,
                                     BorrowedView<const RasterBindingResource> entries,
                                     uint32 runtimeCount,
                                     BindingSetHandle& outSet) noexcept
{
    if (runtimeCount == 0 || entries.IsValid() == false)
    {
        return RasterStatus::InvalidDescription;
    }
    return CreateBindingSnapshot(device, layout, {entries.GetDataOrNull(), entries.GetSize()}, runtimeCount, outSet);
}
RasterStatus PublishBindingSetUpdate(DeviceHandle device,
                                     BindingSetHandle& inoutCurrent,
                                     BindingSetHandle& inoutReplacement) noexcept
{
    const RasterStatus admission = Admission(device, false);
    if (admission != RasterStatus::Ready)
    {
        return admission;
    }
    const Record* currentOrNull = Resolve(inoutCurrent, RasterKind::Set);
    const Record* replacementOrNull = Resolve(inoutReplacement, RasterKind::Set);
    if (currentOrNull == nullptr || replacementOrNull == nullptr)
    {
        return RasterStatus::InvalidHandle;
    }
    if (currentOrNull == replacementOrNull || currentOrNull->Set.Layout != replacementOrNull->Set.Layout)
    {
        return RasterStatus::InvalidDescription;
    }
    constexpr usize SNAPSHOT_COUNT = 2;
    const StaticArray<const Record*, SNAPSHOT_COUNT> candidates{currentOrNull, replacementOrNull};
    for (const Record* candidate : candidates)
    {
        if (candidate->Status != RasterStatus::Ready)
        {
            return candidate->Status == RasterStatus::Pending ? RasterStatus::NotReady : candidate->Status;
        }
    }
    // Publish a new immutable identity without mutating an already encoded set.
    // In-frame publication cannot allocate or collect. Concrete packet leases
    // retain old metadata and native descriptors until submission completion.
    Record& previous = At(RasterKind::Set, RasterAccess::Slot(inoutCurrent));
    previous.Published = false;
    --previous.References;
    inoutCurrent = inoutReplacement;
    inoutReplacement = {};
    return RasterStatus::Ready;
}
RasterStatus GetBindingIndex(DeviceHandle device,
                             BindingSetHandle handle,
                             uint32 binding,
                             uint32 element,
                             RasterBindingIndex& outIndex) noexcept
{
    const RasterStatus admission = Admission(device, false);
    if (admission != RasterStatus::Ready)
    {
        return admission;
    }
    const Record* set = Resolve(handle, RasterKind::Set);
    if (set == nullptr)
    {
        return RasterStatus::InvalidHandle;
    }
    if (set->Status != RasterStatus::Ready)
    {
        return set->Status == RasterStatus::Pending ? RasterStatus::NotReady : set->Status;
    }
    const RasterLayout& layout = set->Set.Description;
    usize descriptor = 0;
    for (usize entry = 0; entry < layout.Count; ++entry)
    {
        const RasterBinding& description = layout.Entries[entry];
        if (description.Binding == binding && (description.Count > 1 || description.IsRuntimeSized == true) &&
            element < description.Count && set->Set.IsPopulated[descriptor + element] == true)
        {
            RasterAccess::SetIndex(handle, { .Binding = binding, .Element = element }, outIndex);
            return RasterStatus::Ready;
        }
        descriptor += description.Count;
    }
    return RasterStatus::InvalidDescription;
}
RasterStatus GetBindingArrayElement(DeviceHandle device,
                                    BindingSetHandle handle,
                                    const RasterBindingIndex& index,
                                    uint32& outElement) noexcept
{
    const RasterStatus admission = Admission(device, false);
    if (admission != RasterStatus::Ready)
    {
        return admission;
    }
    const BindingSetHandle& source = RasterAccess::GetIndexSet(index);
    if (RasterAccess::Owner(source) != RasterAccess::Owner(handle) ||
        RasterAccess::Slot(source) != RasterAccess::Slot(handle) ||
        RasterAccess::Generation(source) != RasterAccess::Generation(handle))
    {
        return RasterStatus::InvalidHandle;
    }
    RasterBindingIndex validated;
    const RasterStatus result = GetBindingIndex(device,
                                                handle,
                                                RasterAccess::GetIndexBinding(index),
                                                RasterAccess::GetIndexElement(index),
                                                validated);
    if (result == RasterStatus::Ready)
    {
        outElement = RasterAccess::GetIndexElement(index);
    }
    return result;
}
namespace
{
RasterStatus ValidateReachableBindings(DeviceHandle device, const RasterDraw& draw, const RasterSet& set) noexcept
{
    const RasterLayout& layout = set.Description;
    usize required = 0;
    usize descriptor = 0;
    for (usize entry = 0; entry < layout.Count; ++entry)
    {
        const RasterBinding& binding = layout.Entries[entry];
        const usize firstDescriptor = descriptor;
        descriptor += binding.Count;
        if (binding.Indexing != RasterBindingIndexing::NonUniform)
        {
            continue;
        }
        for (uint32 element = 0; element < binding.Count; ++element)
        {
            if (set.IsPopulated[firstDescriptor + element] == false)
            {
                continue;
            }
            ++required;
            usize matches = 0;
            for (const RasterBindingIndex& index : draw.ReachableBindings)
            {
                uint32 checkedElement = 0;
                const RasterStatus status = GetBindingArrayElement(device, draw.Bindings, index, checkedElement);
                if (status != RasterStatus::Ready)
                {
                    return status;
                }
                if (RasterAccess::GetIndexBinding(index) == binding.Binding && checkedElement == element)
                {
                    ++matches;
                }
            }
            if (matches != 1)
            {
                return RasterStatus::InvalidDescription;
            }
        }
    }
    return draw.ReachableBindings.GetSize() == required ? RasterStatus::Ready : RasterStatus::InvalidDescription;
}
RasterStatus
ValidatePipeline(DeviceHandle device, const RasterPipelineDescription& description, RasterPipelineInfo& info) noexcept
{
    const auto admission = Admission(device);
    if (admission != RasterStatus::Ready)
    {
        return admission;
    }
    if (description.Streams.IsValid() == false || description.Attributes.IsValid() == false ||
        description.ColorFormats.IsValid() == false || MakeGpuDebugName(description.DebugName, info.DebugName) == false)
    {
        return RasterStatus::InvalidDescription;
    }
    const auto* vertex = Resolve(description.Vertex, RasterKind::Shader);
    const auto* fragment = Resolve(description.Fragment, RasterKind::Shader);
    const auto* layout = Resolve(description.Layout, RasterKind::Layout);
    if (vertex == nullptr || fragment == nullptr || layout == nullptr)
    {
        return RasterStatus::InvalidHandle;
    }
    const Record* dependencies[]{vertex, fragment, layout};
    for (const auto* dependency : dependencies)
    {
        if (dependency->Status != RasterStatus::Ready)
        {
            return dependency->Status == RasterStatus::Pending ? RasterStatus::NotReady : dependency->Status;
        }
    }
    if (description.DebugName.IsEmpty() == true)
    {
        info.DebugName =
            fragment->Shader.DebugName.Text[0] != '\0' ? fragment->Shader.DebugName : vertex->Shader.DebugName;
    }
    if (vertex->Shader.Stage != ShaderStage::Vertex || fragment->Shader.Stage != ShaderStage::Fragment ||
        ShaderFits(vertex->Shader, layout->Layout) == false || ShaderFits(fragment->Shader, layout->Layout) == false ||
        description.Streams.GetSize() > 2 ||
        description.Attributes.GetSize() > backend::RasterLimits().MaxVertexAttributes ||
        description.Attributes.GetSize() != vertex->Shader.InputCount)
    {
        return RasterStatus::InvalidDescription;
    }
    for (usize i = 0; i < layout->Layout.Count; ++i)
    {
        if (layout->Layout.Entries[i].Visibility == RasterVisibility::Compute)
        {
            return RasterStatus::InvalidDescription;
        }
    }
    info.ShouldPrepareAsynchronously = description.ShouldPrepareAsynchronously == true ||
                                       vertex->Shader.ShouldPrepareAsynchronously == true ||
                                       fragment->Shader.ShouldPrepareAsynchronously == true;
    info.Vertex = RasterAccess::Slot(description.Vertex);
    info.Fragment = RasterAccess::Slot(description.Fragment);
    info.Layout = RasterAccess::Slot(description.Layout);
    info.Depth = description.Depth;
    if (static_cast<uint8>(description.Target) > static_cast<uint8>(RasterTarget::Rgba16Float))
    {
        return RasterStatus::InvalidDescription;
    }
    if (description.Target != RasterTarget::Surface)
    {
        const auto format = description.Target == RasterTarget::Rgba16Float  ? RasterFormat::Rgba16Float
                            : description.Target == RasterTarget::Rgba8Unorm ? RasterFormat::Rgba8Unorm
                                                                             : RasterFormat::Rgba8Srgb;
        const auto capabilities = internal::CurrentDeviceProfile().Formats[static_cast<usize>(format)];
        if (capabilities.Uses.ColorAttachment == false || (description.Blend && capabilities.Uses.Blendable == false))
        {
            return RasterStatus::Unsupported;
        }
    }
    info.Blend = description.Blend;
    info.Target = description.Target;
    if (static_cast<uint8>(description.DepthCompare) > static_cast<uint8>(RasterDepthCompare::Always))
    {
        return RasterStatus::InvalidDescription;
    }
    info.DepthWrite = description.DepthWrite;
    info.DepthCompare = description.DepthCompare;
    info.ShouldWriteColor = description.ShouldWriteColor;
    if (static_cast<uint8>(description.FillMode) > static_cast<uint8>(RasterFillMode::Lines))
    {
        return RasterStatus::InvalidDescription;
    }
    if (description.FillMode == RasterFillMode::Lines && internal::CurrentDeviceProfile().Raster.HasLineFill == false)
    {
        return RasterStatus::Unsupported;
    }
    info.FillMode = description.FillMode;
    if (description.ColorFormats.GetSize() > MAX_COLOR_ATTACHMENTS ||
        description.ColorFormats.GetSize() > internal::CurrentDeviceProfile().Interface.MaxColorAttachments ||
        (description.SampleCount != 1 && description.SampleCount != 4) ||
        (description.SampleCount != 1 && description.ColorFormats.IsEmpty() == true) ||
        (description.Stencil == true && description.ColorFormats.IsEmpty() == true) ||
        description.StencilReadMask > STENCIL_MASK || description.StencilWriteMask > STENCIL_MASK ||
        description.StencilReference > STENCIL_MASK)
    {
        return RasterStatus::InvalidDescription;
    }
    // Thanks to Ben Golus, “Anti-aliased Alpha Test: The Esoteric Alpha To Coverage”, “Alpha to Coverage”,
    // for showing how cutout silhouettes use MSAA coverage while retaining depth tests.
    // https://bgolus.medium.com/anti-aliased-alpha-test-the-esoteric-alpha-to-coverage-8b177335ae4f
    if (description.ShouldUseAlphaToCoverage == true &&
        (description.SampleCount == 1 || description.ShouldWriteColor == false || description.Blend == true))
    {
        return RasterStatus::InvalidDescription;
    }
    info.ColorCount = description.ColorFormats.GetSize();
    info.SampleCount = description.SampleCount;
    info.ShouldUseAlphaToCoverage = description.ShouldUseAlphaToCoverage;
    info.Stencil = description.Stencil;
    info.StencilFront = description.StencilFront;
    info.StencilBack = description.StencilBack;
    info.StencilReadMask = description.StencilReadMask;
    info.StencilWriteMask = description.StencilWriteMask;
    info.StencilReference = description.StencilReference;
    const RasterStencilFace faces[]{description.StencilFront, description.StencilBack};
    for (const auto& face : faces)
    {
        if (static_cast<uint8>(face.Compare) > 7 || static_cast<uint8>(face.Fail) > 7 ||
            static_cast<uint8>(face.DepthFail) > 7 || static_cast<uint8>(face.Pass) > 7)
        {
            return RasterStatus::InvalidDescription;
        }
    }
    for (usize i = 0; i < info.ColorCount; ++i)
    {
        const auto format = description.ColorFormats[i];
        if (static_cast<uint8>(format) > static_cast<uint8>(RasterFormat::Bc5RgUnorm))
        {
            return RasterStatus::InvalidDescription;
        }
        const auto caps = internal::CurrentDeviceProfile().Formats[static_cast<usize>(format)];
        const bool shouldRequireBlendableFormat =
            info.Blend == true || (i == 0 && info.ShouldUseAlphaToCoverage == true);
        if (caps.Uses.ColorAttachment == false || (caps.SampleCounts & info.SampleCount) == 0 ||
            (shouldRequireBlendableFormat == true && caps.Uses.Blendable == false) ||
            (info.Stencil == true && caps.StencilAttachment == false))
        {
            return RasterStatus::Unsupported;
        }
        info.ColorFormats[i] = format;
    }
    info.StreamCount = description.Streams.GetSize();
    info.AttributeCount = description.Attributes.GetSize();
    for (usize i = 0; i < info.StreamCount; ++i)
    {
        const auto& stream = description.Streams[i];
        if (stream.Stride == 0 || stream.Stride > internal::CurrentDeviceProfile().Interface.MaxVertexStride ||
            stream.Stride % 4 != 0)
        {
            return RasterStatus::InvalidDescription;
        }
        info.Streams[i] = stream;
    }
    for (usize i = 0; i < info.AttributeCount; ++i)
    {
        const auto& attribute = description.Attributes[i];
        const auto format = static_cast<uint8>(attribute.Format);
        const usize size = (static_cast<usize>(format) + 2) * 4;
        if (format > 2 || attribute.Location >= backend::RasterLimits().MaxVertexAttributes ||
            attribute.Stream >= info.StreamCount || attribute.Offset % 4 != 0 ||
            Fits(attribute.Offset, size, info.Streams[attribute.Stream].Stride) == false)
        {
            return RasterStatus::InvalidDescription;
        }
        for (usize j = 0; j < i; ++j)
        {
            if (attribute.Location == info.Attributes[j].Location)
            {
                return RasterStatus::InvalidDescription;
            }
        }
        bool matched = false;
        for (usize j = 0; j < vertex->Shader.InputCount; ++j)
        {
            if (vertex->Shader.Inputs[j].Location == attribute.Location &&
                vertex->Shader.Inputs[j].Format == attribute.Format)
            {
                matched = true;
            }
        }
        if (matched == false)
        {
            return RasterStatus::InvalidDescription;
        }
        info.Attributes[i] = attribute;
    }
    return RasterStatus::Ready;
}
} // namespace
RasterStatus CreateRasterPipeline(DeviceHandle device,
                                  const RasterPipelineDescription& description,
                                  RasterPipelineHandle& output) noexcept
{
    RasterPipelineInfo info;
    const auto valid = ValidatePipeline(device, description, info);
    if (valid != RasterStatus::Ready)
    {
        return valid;
    }
    return Publish(RasterKind::Pipeline, output, [&](usize slot, Record& record) noexcept {
        record.Pipeline = info;
        BeginPipelinePreparation(record);
        const RasterStatus created = backend::RasterCreatePipeline(slot, info, record.Request);
        // A synchronous completion callback may already have finished the record inside the call.
        FinishPipelinePreparation(record, record.Status != RasterStatus::Pending ? record.Status : created);
        return created;
    });
}
namespace
{
RasterStatus ValidateDraw(DeviceHandle device, const RasterDraw& draw, RasterPacket& packet) noexcept
{
    const auto admission = Admission(device, false);
    if (admission != RasterStatus::Ready)
    {
        return admission;
    }
    if (draw.Vertices.IsValid() == false || draw.ReachableBindings.IsValid() == false)
    {
        return RasterStatus::InvalidDescription;
    }
    Record* pipeline = Resolve(draw.Pipeline, RasterKind::Pipeline);
    const auto* set = Resolve(draw.Bindings, RasterKind::Set);
    // R12a: only an indirect packet may omit its index buffer and select non-indexed commands.
    const bool hasIndirect = RasterAccess::Owner(draw.Indirect) != 0;
    const bool isIndexed = hasIndirect == false || RasterAccess::Owner(draw.Indices) != 0;
    const Record* indicesOrNull = isIndexed == true ? Resolve(draw.Indices, RasterKind::Buffer) : nullptr;
    if (pipeline == nullptr || set == nullptr || (isIndexed == true && indicesOrNull == nullptr))
    {
        return RasterStatus::InvalidHandle;
    }
    NoteFirstUseMiss(*pipeline);
    const Record* dependencies[]{pipeline, set, isIndexed == true ? indicesOrNull : set};
    for (const auto* dependency : dependencies)
    {
        if (dependency->Status != RasterStatus::Ready)
        {
            return dependency->Status == RasterStatus::Pending ? RasterStatus::NotReady : dependency->Status;
        }
    }
    const RasterStatus offsetsStatus = ValidateBindingOffsets(set->Set, draw.BindingOffsets);
    if (offsetsStatus != RasterStatus::Ready)
    {
        return offsetsStatus;
    }
    const RasterStatus reachableStatus = ValidateReachableBindings(device, draw, set->Set);
    if (reachableStatus != RasterStatus::Ready)
    {
        return reachableStatus;
    }
    packet.BindingOffsets = draw.BindingOffsets;
    packet.DynamicOffsetCount = CollectDynamicOffsets(At(RasterKind::Layout, set->Set.Layout).Layout,
                                                      draw.BindingOffsets,
                                                      packet.DynamicOffsets);
    const auto& info = pipeline->Pipeline;
    if (set->Set.Layout != info.Layout ||
        ShaderFits(At(RasterKind::Shader, info.Vertex).Shader, set->Set.Description) == false ||
        ShaderFits(At(RasterKind::Shader, info.Fragment).Shader, set->Set.Description) == false ||
        draw.Vertices.GetSize() != info.StreamCount || draw.VertexCount == 0 || draw.InstanceCount == 0 ||
        draw.InstanceCount > MAX_DRAW_INSTANCES)
    {
        return RasterStatus::InvalidDescription;
    }
    usize width = 0;
    if (isIndexed == true)
    {
        if (draw.IndexCount == 0 || draw.IndexCount % TRIANGLE_VERTEX_COUNT != 0 ||
            (indicesOrNull->Buffer.Role != BufferRole::Index16 && indicesOrNull->Buffer.Role != BufferRole::Index32))
        {
            return RasterStatus::InvalidDescription;
        }
        width = indicesOrNull->Buffer.Role == BufferRole::Index16 ? sizeof(uint16) : sizeof(uint32);
        if (draw.IndexOffset % width != 0 || draw.IndexCount > ~usize{0} / width ||
            Fits(draw.IndexOffset, static_cast<usize>(draw.IndexCount) * width, indicesOrNull->Buffer.Size) == false)
        {
            return RasterStatus::InvalidDescription;
        }
        // Every index must address a vertex and none may be a restart value (mapped to RESTART_INDEX_MAXIMUM).
        if (ComputeIndexRangeMaximum(indicesOrNull->Indices,
                                     indicesOrNull->IndexBlockMaxima,
                                     width,
                                     draw.IndexOffset / width,
                                     draw.IndexCount) >= draw.VertexCount)
        {
            return RasterStatus::InvalidDescription;
        }
    }
    else if (draw.IndexOffset != 0 || draw.IndexCount != 0)
    {
        return RasterStatus::InvalidDescription;
    }
    if (hasIndirect == true)
    {
        const auto compute = ComputeAdmission(device, false);
        if (compute != RasterStatus::Ready)
        {
            return compute;
        }
        const auto* indirect = Resolve(draw.Indirect, RasterKind::Buffer);
        if (indirect == nullptr)
        {
            return RasterStatus::InvalidHandle;
        }
        if (indirect->Status != RasterStatus::Ready)
        {
            return indirect->Status == RasterStatus::Pending ? RasterStatus::NotReady : indirect->Status;
        }
        const IndirectCapabilities limits = CurrentDeviceProfile().Indirect;
        if (isIndexed == false && limits.HasNonIndexedDraws == false)
        {
            return RasterStatus::Unsupported;
        }
        const usize argumentBytes =
            isIndexed == true ? sizeof(IndexedIndirectArguments) : sizeof(DrawIndirectArguments);
        const usize stride = draw.IndirectStride == 0 ? argumentBytes : draw.IndirectStride;
        usize span = 0;
        if (indirect->Buffer.Role != BufferRole::StorageIndirect || draw.IndirectCount == 0 ||
            draw.IndirectCount > limits.MaxCommandsPerDraw ||
            draw.IndirectOffset % INDIRECT_ARGUMENT_ALIGNMENT_BYTES != 0 ||
            stride % INDIRECT_ARGUMENT_ALIGNMENT_BYTES != 0 || stride < argumentBytes ||
            ComputeIndirectSpan({ .Count = draw.IndirectCount, .Stride = stride, .ArgumentBytes = argumentBytes },
                                span) == false ||
            Fits(draw.IndirectOffset, span, indirect->Buffer.Size) == false)
        {
            return RasterStatus::InvalidDescription;
        }
        packet.Indirect = RasterAccess::Slot(draw.Indirect);
        packet.IndirectOffset = draw.IndirectOffset;
        packet.IndirectCount = draw.IndirectCount;
        packet.IndirectStride = stride;
    }
    else if (draw.IndirectOffset != 0 || draw.IndirectCount != 1 || draw.IndirectStride != 0)
    {
        return RasterStatus::InvalidDescription;
    }
    packet.Pipeline = RasterAccess::Slot(draw.Pipeline);
    packet.Set = RasterAccess::Slot(draw.Bindings);
    packet.Indices = isIndexed == true ? RasterAccess::Slot(draw.Indices) : RASTER_INVALID;
    packet.IndexOffset = draw.IndexOffset;
    packet.IndexCount = draw.IndexCount;
    packet.InstanceCount = draw.InstanceCount;
    packet.Index32 = width == sizeof(uint32);
    for (usize i = 0; i < info.StreamCount; ++i)
    {
        const auto& slice = draw.Vertices[i];
        const auto* buffer = Resolve(slice.Buffer, RasterKind::Buffer);
        if (buffer == nullptr)
        {
            return RasterStatus::InvalidHandle;
        }
        if (buffer->Status != RasterStatus::Ready)
        {
            return buffer->Status == RasterStatus::Pending ? RasterStatus::NotReady : buffer->Status;
        }
        const usize count = info.Streams[i].PerInstance ? draw.InstanceCount : draw.VertexCount;
        if ((buffer->Buffer.Role != BufferRole::Vertex && buffer->Buffer.Role != BufferRole::StorageVertex) ||
            slice.Offset % internal::BUFFER_ALIGNMENT_BYTES != 0 ||
            Fits(slice.Offset, slice.Size, buffer->Buffer.Size) == false || count > slice.Size / info.Streams[i].Stride)
        {
            return RasterStatus::InvalidDescription;
        }
        packet.Vertices[i] = RasterAccess::Slot(slice.Buffer);
        packet.Offsets[i] = slice.Offset;
        packet.Sizes[i] = slice.Size;
    }
    pipeline->Preparation.HasBeenDrawn = true;
    return RasterStatus::Ready;
}
RasterStatus ReserveFrameSubmission() noexcept
{
    if (GetRasterState().FrameSubmission != 0)
    {
        return RasterStatus::Ready;
    }
    if (GetRasterState().Submissions.Next == 0)
    {
        return RasterStatus::IdentityExhausted;
    }
    const auto result = backend::RasterReserveSubmission();
    if (result == RasterStatus::Ready)
    {
        GetRasterState().FrameSubmission = GetRasterState().Submissions.Next;
    }
    return result;
}
RasterStatus PreparePacket(const RasterPacket& packet) noexcept
{
    if (GetRasterState().ShouldBeginRasterPassAfterSpatialUpscale == true)
    {
        return RasterStatus::InvalidState;
    }
    if (GetRasterState().DrawCount >= CurrentDeviceProfile().Raster.DrawsPerFrame)
    {
        return RasterStatus::CapacityExceeded;
    }
    const auto reservation = ReserveFrameSubmission();
    if (reservation != RasterStatus::Ready)
    {
        return reservation;
    }
    if (ClaimRasterFrame() == false)
    {
        return RasterStatus::InvalidState;
    }
    FrameRetain(RasterKind::Pipeline, packet.Pipeline);
    FrameRetain(RasterKind::Set, packet.Set);
    if (packet.Indices != RASTER_INVALID)
    {
        FrameRetain(RasterKind::Buffer, packet.Indices);
    }
    if (packet.Indirect != RASTER_INVALID)
    {
        FrameRetain(RasterKind::Buffer, packet.Indirect);
    }
    for (usize i = 0; i < At(RasterKind::Pipeline, packet.Pipeline).Pipeline.StreamCount; ++i)
    {
        FrameRetain(RasterKind::Buffer, packet.Vertices[i]);
    }
    RetainPacketTextures(packet);
    ++GetRasterState().DrawCount;
    return RasterStatus::Ready;
}
RasterStatus EncodePacket(const RasterPacket& packet) noexcept
{
    const RasterStatus status = PreparePacket(packet);
    return status == RasterStatus::Ready ? backend::RasterDraw(packet) : status;
}
} // namespace
RasterStatus DrawIndexed(DeviceHandle device, const RasterDraw& draw) noexcept
{
    if (FrameOpen() == false || GetRasterState().ShouldBeginRasterPassAfterSpatialUpscale == true)
    {
        const auto admission = Admission(device, false);
        return admission == RasterStatus::Ready ? RasterStatus::InvalidState : admission;
    }
    RasterPacket packet;
    const auto valid = ValidateDraw(device, draw, packet);
    if (valid != RasterStatus::Ready)
    {
        return valid;
    }
    const RasterStatus compatible = ValidatePacketPass(packet, GetRasterState().RasterPass, true);
    return compatible == RasterStatus::Ready ? EncodePacket(packet) : compatible;
}

namespace internal
{
void RasterExpect(uint32 request, RasterCallbacks callbacks) noexcept
{
    for (StorageTable<Record>& records : GetRasterState().Records)
    {
        for (auto& record : records)
        {
            if (record.Owner != 0 && record.Request == request)
            {
                record.Callbacks = static_cast<uint32>(callbacks);
                return;
            }
        }
    }
}
bool IsRasterRequestCurrent(RasterRequestIdentity identity) noexcept
{
    const StorageTable<Record>& records = GetRasterState().Records[static_cast<usize>(identity.Kind)];
    if (identity.ResourceSlot >= records.GetSize())
    {
        return false;
    }
    const Record& record = records[identity.ResourceSlot];
    return record.Owner != 0 && record.Request == identity.Request && record.Callbacks != 0;
}
void RasterComplete(uint32 request, RasterStatus status) noexcept
{
    for (StorageTable<Record>& records : GetRasterState().Records)
    {
        for (auto& record : records)
        {
            if (record.Owner != 0 && record.Request == request && record.Callbacks != 0)
            {
                --record.Callbacks;
                if (status != RasterStatus::Ready)
                {
                    record.Status = status;
                }
                else if (record.Callbacks == 0 && record.Status == RasterStatus::Pending)
                {
                    record.Status = RasterStatus::Ready;
                }
                FinishPipelinePreparation(record, record.Status);
                return;
            }
        }
    }
}
void RasterFail(uint32 request, RasterStatus status) noexcept
{
    for (StorageTable<Record>& records : GetRasterState().Records)
    {
        for (auto& record : records)
        {
            if (record.Owner != 0 && record.Request == request)
            {
                record.Status = status;
                FinishPipelinePreparation(record, status);
                return;
            }
        }
    }
}
bool PrepareRasterFrame() noexcept
{
    return backend::RasterPrepareStorage() == RasterStatus::Ready;
}
void RasterBeginFrame() noexcept
{
    GetRasterState().FrameSubmission = 0;
    GetRasterState().DrawCount = 0;
    GetRasterState().NativeComputePassCount = 0;
    GetRasterState().RasterPass = {};
    GetRasterState().IsGraphExecuting = false;
    GetRasterState().ShouldBeginRasterPassAfterSpatialUpscale = false;
    GetRasterState().IsSurfaceColorDefined = true;
    GetRasterState().IsSurfaceDepthDefined = false;
    Collect();
}
void RasterEndFrame(bool accepted) noexcept
{
    if (GetRasterState().FrameSubmission != 0 && accepted)
    {
        (void)GetRasterState().Submissions.Take();
        if (GetRasterState().FirstAcceptedSubmission == 0)
        {
            GetRasterState().FirstAcceptedSubmission = GetRasterState().FrameSubmission;
        }
        GetRasterState().LastAcceptedSubmission = GetRasterState().FrameSubmission;
        backend::RasterSubmit(GetRasterState().FrameSubmission);
    }
    if (accepted == false)
    {
        backend::RasterDiscardSubmission();
    }
    for (StorageTable<Record>& records : GetRasterState().Records)
    {
        for (auto& record : records)
        {
            if (record.InFrame == false)
            {
                continue;
            }
            if (accepted)
            {
                record.LastUse = GetRasterState().FrameSubmission;
                if (&records == &GetRasterState().Records[static_cast<usize>(RasterKind::Texture)])
                {
                    record.TextureUse = record.FrameTextureUse;
                    record.ColorDefined = record.FrameColorDefined;
                    record.DepthDefined = record.FrameDepthDefined;
                    record.StencilDefined = record.FrameStencilDefined;
                    for (usize i = 0; i < record.AttachmentState.GetSize(); ++i)
                    {
                        record.AttachmentState[i] = record.FrameAttachmentState[i];
                    }
                    ++record.TextureRevision;
                }
            }
            if (accepted && record.FrameBufferWritten)
            {
                ++record.BufferRevision;
            }
            record.FrameBufferWritten = false;
            record.InFrame = false;
            --record.References;
        }
    }
    GetRasterState().FrameSubmission = 0;
    Collect();
}
void ReleaseRasterResources() noexcept
{
    // Shutdown owns all physical release. Native reset waits or drops the lost
    // device; browser callbacks retain their stable bookkeeping until delivery.
    backend::RayDrain();
    backend::RasterReset();
    backend::TimingReset();
    backend::ResetPassTimings();
    backend::LifetimeReset();
    ResetLifetimeRecords();
    ResetGraphRecords();
    for (usize kind = KINDS; kind-- > 0;)
    {
        for (usize slot = 0; slot < GetRasterState().Records[kind].GetSize(); ++slot)
        {
            Record& record = GetRasterState().Records[kind][slot];
            if (record.Owner == 0)
            {
                continue;
            }
            if (static_cast<RasterKind>(kind) == RasterKind::ComputePipeline &&
                record.Compute.Native.SubmitOrNull != nullptr)
            {
                record.Compute.Native.DrainOrNull(record.Compute.Native.ContextOrNull);
                record.Compute.Native.ReleaseOrNull(record.Compute.Native.ContextOrNull);
            }
            backend::RasterDestroy(static_cast<RasterKind>(kind), slot);
            ReleaseResourceStorage(record.StorageBytes);
            const auto generation = RasterNextGeneration(record.Generation);
            ReleaseHostStorage(record.AuxiliaryHostBytes);
            record.CpuTexture.Reset();
            record.Ray.Reset();
            record = {};
            record.Generation = generation;
        }
    }
    backend::RasterShutdown();
    GetRasterState().PipelinePreparation = {};
    GetRasterState().FirstAcceptedSubmission = 0;
    GetRasterState().LastAcceptedSubmission = 0;
    GetRasterState().FrameSubmission = 0;
    GetRasterState().DrawCount = 0;
    GetRasterState().NativeComputePassCount = 0;
}
} // namespace internal
RasterStatus GetAllocationTelemetry(DeviceHandle device, AllocationTelemetry& output) noexcept
{
    const auto status = Admission(device, false);
    if (status == RasterStatus::InvalidHandle)
    {
        return status;
    }
    output = {};
    if (status != RasterStatus::Ready)
    {
        return status;
    }
    output.BindingDescriptors = CountBindingDescriptors();
    for (const Record& record : GetRasterState().Records[static_cast<usize>(RasterKind::Set)])
    {
        if (record.Owner != 0 && record.Published == false)
        {
            output.RetiringBindingDescriptors += record.Set.Description.DescriptorCount;
        }
    }
    internal::DescriptorArenaUsage arenaUsage;
    output.DescriptorArenasAvailable = backend::GetDescriptorArenaUsage(arenaUsage);
    output.DescriptorArenaPools = arenaUsage.Pools;
    output.ReservedArenaDescriptors = arenaUsage.ReservedDescriptors;
    static uint64 lastOwner = 0, peak = 0, blockPeak = 0;
    const auto owner = internal::DeviceOwner();
    if (lastOwner != owner)
    {
        lastOwner = owner;
        peak = 0;
        blockPeak = 0;
    }
    output.ApiBytesAvailable = backend::Kind() == Backend::Metal || backend::Kind() == Backend::Vulkan ||
                               backend::Kind() == Backend::Direct3D12;
    for (usize kind = 0; kind < 2; ++kind)
    {
        for (usize slot = 0; slot < GetRasterState().Records[kind].GetSize(); ++slot)
        {
            const Record& record = GetRasterState().Records[kind][slot];
            if (record.Owner == 0)
            {
                continue;
            }
            output.LogicalBytes += record.StorageBytes;
            uint64 bytes = 0;
            if (backend::RasterAllocationBytes(static_cast<RasterKind>(kind), slot, bytes) == false)
            {
                output.ApiBytesAvailable = false;
                continue;
            }
            if (foundation::TryAdd(output.ApiBytes, bytes, output.ApiBytes) == false ||
                (record.Published == false &&
                 foundation::TryAdd(output.RetiringApiBytes, bytes, output.RetiringApiBytes) == false))
            {
                output = {};
                return RasterStatus::CapacityExceeded;
            }
        }
    }
    if (output.ApiBytesAvailable == false)
    {
        output.ApiBytes = 0;
        output.RetiringApiBytes = 0;
    }
    else if (output.ApiBytes > peak)
    {
        peak = output.ApiBytes;
    }
    output.PeakObservedApiBytes = peak;
    output.AllocatorBlockBytesAvailable = backend::AllocatorBlockBytes(output.AllocatorBlockBytes);
    if (output.AllocatorBlockBytesAvailable && output.AllocatorBlockBytes > blockPeak)
    {
        blockPeak = output.AllocatorBlockBytes;
    }
    output.PeakObservedAllocatorBlockBytes = output.AllocatorBlockBytesAvailable ? blockPeak : 0;
    return RasterStatus::Ready;
}
RasterStatus GetStorageUsage(DeviceHandle device, StorageUsage& output) noexcept
{
    const auto status = Admission(device, false);
    if (status == RasterStatus::InvalidHandle)
    {
        return status;
    }
    output = {};
    if (status != RasterStatus::Ready)
    {
        return status;
    }
    output = CurrentStorageUsage();
    for (StorageTable<Record>& records : GetRasterState().Records)
    {
        for (const auto& record : records)
        {
            if (record.Owner == 0)
            {
                continue;
            }
            if (record.Published)
            {
                ++output.PublishedRecords;
            }
            else
            {
                ++output.DetachedRecords;
            }
            if (record.Status == RasterStatus::Pending || record.Callbacks != 0)
            {
                ++output.PendingRecords;
            }
        }
    }
    return RasterStatus::Ready;
}
RasterStatus GetStatus(DeviceHandle device, BufferHandle handle) noexcept
{
    const auto admission = Admission(device, false);
    if (admission != RasterStatus::Ready)
    {
        return admission;
    }
    Collect();
    const auto current = Admission(device, false);
    if (current != RasterStatus::Ready)
    {
        return current;
    }
    const auto* record = Resolve(handle, RasterKind::Buffer);
    return record == nullptr ? RasterStatus::InvalidHandle : record->Status;
}
RasterStatus Destroy(DeviceHandle device, BufferHandle& handle) noexcept
{
    const auto admission = Admission(device);
    if (admission != RasterStatus::Ready)
    {
        return admission;
    }
    auto* record = Resolve(handle, RasterKind::Buffer);
    if (record == nullptr)
    {
        return RasterStatus::InvalidHandle;
    }
    record->Published = false;
    --record->References;
    handle = {};
    Collect();
    return RasterStatus::Ready;
}
namespace
{
RasterStatus AdmitDebugName(DeviceHandle device, RasterKind kind, bool shouldMutate) noexcept
{
    const RasterStatus admission = Admission(device, shouldMutate);
    if (admission == RasterStatus::Ready && (kind == RasterKind::RayGeometry || kind == RasterKind::RayScene) &&
        backend::RayLimits().InlineQueries == false)
    {
        return RasterStatus::Unsupported;
    }
    return admission;
}
template <typename T>
RasterStatus
SetResourceDebugName(DeviceHandle device, T handle, RasterKind kind, BorrowedView<const char> name) noexcept
{
    const RasterStatus admission = AdmitDebugName(device, kind, true);
    if (admission != RasterStatus::Ready)
    {
        return admission;
    }
    GpuDebugName validated;
    if (MakeGpuDebugName(name, validated) == false)
    {
        return RasterStatus::InvalidDescription;
    }
    Record* recordOrNull = Resolve(handle, kind);
    if (recordOrNull == nullptr)
    {
        return RasterStatus::InvalidHandle;
    }
    // Capacity covers the longest valid name plus the suffix; buffers and empty names get none.
    DepthDebugName depthName;
    if (kind == RasterKind::Texture && validated.Text[0] != '\0')
    {
        static_cast<void>(depthName.TryAssign(validated.Text.GetData()));
        static_cast<void>(depthName.TryAppend(DEPTH_DEBUG_NAME_SUFFIX));
    }
    recordOrNull->DebugName = validated;
    const RasterDebugNames names
    {
        .Name = validated.Text.GetData(),
        .DepthName = depthName.GetData(),
    };
    backend::RasterSetDebugName(kind, RasterAccess::Slot(handle), names);
    return RasterStatus::Ready;
}
template <typename T>
RasterStatus GetResourceDebugName(DeviceHandle device, T handle, RasterKind kind, GpuDebugName& outName) noexcept
{
    const RasterStatus admission = AdmitDebugName(device, kind, false);
    if (admission != RasterStatus::Ready)
    {
        return admission;
    }
    const Record* recordOrNull = Resolve(handle, kind);
    if (recordOrNull == nullptr)
    {
        return RasterStatus::InvalidHandle;
    }
    outName = recordOrNull->DebugName;
    return RasterStatus::Ready;
}
} // namespace
RasterStatus SetDebugName(DeviceHandle device, BufferHandle buffer, BorrowedView<const char> name) noexcept
{
    return SetResourceDebugName(device, buffer, RasterKind::Buffer, name);
}
RasterStatus SetDebugName(DeviceHandle device, TextureHandle texture, BorrowedView<const char> name) noexcept
{
    return SetResourceDebugName(device, texture, RasterKind::Texture, name);
}
RasterStatus SetDebugName(DeviceHandle device, RayGeometryHandle geometry, BorrowedView<const char> name) noexcept
{
    return SetResourceDebugName(device, geometry, RasterKind::RayGeometry, name);
}
RasterStatus SetDebugName(DeviceHandle device, RaySceneHandle scene, BorrowedView<const char> name) noexcept
{
    return SetResourceDebugName(device, scene, RasterKind::RayScene, name);
}
RasterStatus GetDebugName(DeviceHandle device, BufferHandle buffer, GpuDebugName& outName) noexcept
{
    return GetResourceDebugName(device, buffer, RasterKind::Buffer, outName);
}
RasterStatus GetDebugName(DeviceHandle device, TextureHandle texture, GpuDebugName& outName) noexcept
{
    return GetResourceDebugName(device, texture, RasterKind::Texture, outName);
}
RasterStatus GetDebugName(DeviceHandle device, RayGeometryHandle geometry, GpuDebugName& outName) noexcept
{
    return GetResourceDebugName(device, geometry, RasterKind::RayGeometry, outName);
}
RasterStatus GetDebugName(DeviceHandle device, RaySceneHandle scene, GpuDebugName& outName) noexcept
{
    return GetResourceDebugName(device, scene, RasterKind::RayScene, outName);
}
RasterStatus GetStatus(DeviceHandle device, TextureHandle handle) noexcept
{
    const auto admission = Admission(device, false);
    if (admission != RasterStatus::Ready)
    {
        return admission;
    }
    Collect();
    const auto current = Admission(device, false);
    if (current != RasterStatus::Ready)
    {
        return current;
    }
    const auto* record = Resolve(handle, RasterKind::Texture);
    return record == nullptr ? RasterStatus::InvalidHandle : record->Status;
}
RasterStatus Destroy(DeviceHandle device, TextureHandle& handle) noexcept
{
    const auto admission = Admission(device);
    if (admission != RasterStatus::Ready)
    {
        return admission;
    }
    auto* record = Resolve(handle, RasterKind::Texture);
    if (record == nullptr)
    {
        return RasterStatus::InvalidHandle;
    }
    if (record->ServiceOwned)
    {
        return RasterStatus::InvalidState;
    }
    record->Published = false;
    --record->References;
    handle = {};
    Collect();
    return RasterStatus::Ready;
}
RasterStatus GetStatus(DeviceHandle device, TextureViewHandle handle) noexcept
{
    const auto admission = Admission(device, false);
    if (admission != RasterStatus::Ready)
    {
        return admission;
    }
    Collect();
    const auto current = Admission(device, false);
    if (current != RasterStatus::Ready)
    {
        return current;
    }
    const auto* record = Resolve(handle, RasterKind::View);
    return record == nullptr ? RasterStatus::InvalidHandle : record->Status;
}
RasterStatus Destroy(DeviceHandle device, TextureViewHandle& handle) noexcept
{
    const auto admission = Admission(device);
    if (admission != RasterStatus::Ready)
    {
        return admission;
    }
    auto* record = Resolve(handle, RasterKind::View);
    if (record == nullptr)
    {
        return RasterStatus::InvalidHandle;
    }
    record->Published = false;
    --record->References;
    handle = {};
    Collect();
    return RasterStatus::Ready;
}
RasterStatus GetStatus(DeviceHandle device, SamplerHandle handle) noexcept
{
    const auto admission = Admission(device, false);
    if (admission != RasterStatus::Ready)
    {
        return admission;
    }
    Collect();
    const auto current = Admission(device, false);
    if (current != RasterStatus::Ready)
    {
        return current;
    }
    const auto* record = Resolve(handle, RasterKind::Sampler);
    return record == nullptr ? RasterStatus::InvalidHandle : record->Status;
}
RasterStatus Destroy(DeviceHandle device, SamplerHandle& handle) noexcept
{
    const auto admission = Admission(device);
    if (admission != RasterStatus::Ready)
    {
        return admission;
    }
    auto* record = Resolve(handle, RasterKind::Sampler);
    if (record == nullptr)
    {
        return RasterStatus::InvalidHandle;
    }
    record->Published = false;
    --record->References;
    handle = {};
    Collect();
    return RasterStatus::Ready;
}
RasterStatus GetStatus(DeviceHandle device, RasterShaderHandle handle) noexcept
{
    const auto admission = Admission(device, false);
    if (admission != RasterStatus::Ready)
    {
        return admission;
    }
    Collect();
    const auto current = Admission(device, false);
    if (current != RasterStatus::Ready)
    {
        return current;
    }
    const auto* record = Resolve(handle, RasterKind::Shader);
    return record == nullptr ? RasterStatus::InvalidHandle : record->Status;
}
RasterStatus Destroy(DeviceHandle device, RasterShaderHandle& handle) noexcept
{
    const auto admission = Admission(device);
    if (admission != RasterStatus::Ready)
    {
        return admission;
    }
    auto* record = Resolve(handle, RasterKind::Shader);
    if (record == nullptr)
    {
        return RasterStatus::InvalidHandle;
    }
    record->Published = false;
    --record->References;
    handle = {};
    Collect();
    return RasterStatus::Ready;
}
RasterStatus GetStatus(DeviceHandle device, BindingLayoutHandle handle) noexcept
{
    const auto admission = Admission(device, false);
    if (admission != RasterStatus::Ready)
    {
        return admission;
    }
    Collect();
    const auto current = Admission(device, false);
    if (current != RasterStatus::Ready)
    {
        return current;
    }
    const auto* record = Resolve(handle, RasterKind::Layout);
    return record == nullptr ? RasterStatus::InvalidHandle : record->Status;
}
RasterStatus Destroy(DeviceHandle device, BindingLayoutHandle& handle) noexcept
{
    const auto admission = Admission(device);
    if (admission != RasterStatus::Ready)
    {
        return admission;
    }
    auto* record = Resolve(handle, RasterKind::Layout);
    if (record == nullptr)
    {
        return RasterStatus::InvalidHandle;
    }
    record->Published = false;
    --record->References;
    handle = {};
    Collect();
    return RasterStatus::Ready;
}
RasterStatus GetStatus(DeviceHandle device, BindingSetHandle handle) noexcept
{
    const auto admission = Admission(device, false);
    if (admission != RasterStatus::Ready)
    {
        return admission;
    }
    Collect();
    const auto current = Admission(device, false);
    if (current != RasterStatus::Ready)
    {
        return current;
    }
    const auto* record = Resolve(handle, RasterKind::Set);
    return record == nullptr ? RasterStatus::InvalidHandle : record->Status;
}
RasterStatus Destroy(DeviceHandle device, BindingSetHandle& handle) noexcept
{
    const auto admission = Admission(device);
    if (admission != RasterStatus::Ready)
    {
        return admission;
    }
    auto* record = Resolve(handle, RasterKind::Set);
    if (record == nullptr)
    {
        return RasterStatus::InvalidHandle;
    }
    record->Published = false;
    --record->References;
    handle = {};
    Collect();
    return RasterStatus::Ready;
}
RasterStatus GetStatus(DeviceHandle device, RasterPipelineHandle handle) noexcept
{
    const auto admission = Admission(device, false);
    if (admission != RasterStatus::Ready)
    {
        return admission;
    }
    Collect();
    const auto current = Admission(device, false);
    if (current != RasterStatus::Ready)
    {
        return current;
    }
    const auto* record = Resolve(handle, RasterKind::Pipeline);
    return record == nullptr ? RasterStatus::InvalidHandle : record->Status;
}
RasterStatus Destroy(DeviceHandle device, RasterPipelineHandle& handle) noexcept
{
    const auto admission = Admission(device);
    if (admission != RasterStatus::Ready)
    {
        return admission;
    }
    auto* record = Resolve(handle, RasterKind::Pipeline);
    if (record == nullptr)
    {
        return RasterStatus::InvalidHandle;
    }
    if (record->ServiceOwned)
    {
        return RasterStatus::InvalidState;
    }
    record->Published = false;
    --record->References;
    handle = {};
    Collect();
    return RasterStatus::Ready;
}
} // namespace ludus::graphics::rhi

#include "internal/lifetime_services.h"
#include "internal/mutable_transfers.h"

#include "internal/compute_services.h"

#include "internal/graph_lowering_site.h"
#include "internal/graph_queue_plan.h"
#include "internal/queue_domains.h"

// The ordered encoder calls the queue planner and backend queue contract declared above.
#include "internal/ordered_graph.h"

#include "internal/ray_services.h"

namespace ludus::graphics::rhi
{
namespace
{
RasterStatus CpuTextureContent(const Record& record, uint32 mip, TextureCpuContent& output) noexcept
{
    if (record.Status != RasterStatus::Ready)
    {
        return record.Status == RasterStatus::Pending ? RasterStatus::NotReady : record.Status;
    }
    if (record.CpuTexture.Get() == nullptr)
    {
        return RasterStatus::Unsupported;
    }
    if (mip >= record.Texture.MipLevels)
    {
        return RasterStatus::InvalidDescription;
    }
    const auto& source = *record.CpuTexture;
    uint32 width = record.Texture.Width, height = record.Texture.Height;
    for (uint32 level = 0; level < mip; ++level)
    {
        width = width > 1 ? width / 2 : 1;
        height = height > 1 ? height / 2 : 1;
    }
    const auto& range = source.Mips[mip];
    output = {source.Bytes.GetData() + range.Offset,
              range.RowPitch * height,
              range.RowPitch,
              width,
              height,
              record.Texture.Format};
    return RasterStatus::Ready;
}
} // namespace
RasterStatus
GetTextureCpuContent(DeviceHandle device, TextureHandle handle, uint32 mip, TextureCpuContent& output) noexcept
{
    const auto status = Admission(device, false);
    if (status != RasterStatus::Ready)
    {
        return status;
    }
    Collect();
    const auto* record = Resolve(handle, RasterKind::Texture);
    return record == nullptr ? RasterStatus::InvalidHandle : CpuTextureContent(*record, mip, output);
}
RasterStatus
GetTextureCpuContent(DeviceHandle device, TextureViewHandle handle, uint32 mip, TextureCpuContent& output) noexcept
{
    const auto status = Admission(device, false);
    if (status != RasterStatus::Ready)
    {
        return status;
    }
    Collect();
    const auto* record = Resolve(handle, RasterKind::View);
    if (record == nullptr)
    {
        return RasterStatus::InvalidHandle;
    }
    if (record->Status != RasterStatus::Ready)
    {
        return record->Status == RasterStatus::Pending ? RasterStatus::NotReady : record->Status;
    }
    if (mip >= record->View.MipCount)
    {
        return RasterStatus::InvalidDescription;
    }
    return CpuTextureContent(At(RasterKind::Texture, record->TextureSlot), record->View.BaseMip + mip, output);
}
} // namespace ludus::graphics::rhi

#include "internal/native_interop_services.h"

namespace ludus::graphics::rhi
{
RasterStatus GetStatus(DeviceHandle device, SpatialUpscalerHandle upscaler) noexcept
{
    const RasterStatus admission = Admission(device, false);
    if (admission != RasterStatus::Ready)
    {
        return admission;
    }
    Collect();
    const RasterStatus current = Admission(device, false);
    if (current != RasterStatus::Ready)
    {
        return current;
    }
    const Record* recordOrNull = Resolve(upscaler, RasterKind::SpatialUpscaler);
    return recordOrNull == nullptr ? RasterStatus::InvalidHandle : recordOrNull->Status;
}
RasterStatus Destroy(DeviceHandle device, SpatialUpscalerHandle& inoutUpscaler) noexcept
{
    const RasterStatus admission = Admission(device);
    if (admission != RasterStatus::Ready)
    {
        return admission;
    }
    Record* recordOrNull = Resolve(inoutUpscaler, RasterKind::SpatialUpscaler);
    if (recordOrNull == nullptr)
    {
        return RasterStatus::InvalidHandle;
    }
    recordOrNull->Published = false;
    --recordOrNull->References;
    inoutUpscaler = {};
    Collect();
    return RasterStatus::Ready;
}

} // namespace ludus::graphics::rhi

namespace ludus::graphics::rhi
{
RasterStatus GetSpatialUpscaleCapabilities(DeviceHandle device, SpatialUpscaleCapabilities& outCapabilities) noexcept
{
    const RasterStatus status = Admission(device, false);
    if (status == RasterStatus::Ready)
    {
        outCapabilities.IsMetalFxSpatialSupported = backend::IsMetalFxSpatialSupported();
    }
    return status;
}
RasterStatus CreateSpatialUpscaler(DeviceHandle device,
                                   const SpatialUpscalerDescription& description,
                                   SpatialUpscalerHandle& outUpscaler) noexcept
{
    const RasterStatus status = Admission(device);
    if (status != RasterStatus::Ready)
    {
        return status;
    }
    const uint32 maximum = CurrentDeviceProfile().Raster.MaxTextureDimension2D;
    if (description.InputWidth == 0 || description.InputHeight == 0 ||
        description.OutputWidth < description.InputWidth || description.OutputHeight < description.InputHeight ||
        description.OutputWidth > maximum || description.OutputHeight > maximum ||
        (description.ColorProcessing != SpatialUpscaleColorProcessing::Linear &&
         description.ColorProcessing != SpatialUpscaleColorProcessing::Perceptual))
    {
        return RasterStatus::InvalidDescription;
    }
    if (backend::IsMetalFxSpatialSupported() == false)
    {
        return RasterStatus::Unsupported;
    }
    return Publish(RasterKind::SpatialUpscaler, outUpscaler, [&](usize slot, Record& outRecord) noexcept {
        outRecord.SpatialUpscaler = description;
        return backend::SpatialUpscaleCreate(slot, description);
    });
}
RasterStatus EncodeSpatialUpscale(DeviceHandle device,
                                  SpatialUpscalerHandle upscaler,
                                  TextureHandle source,
                                  TextureHandle destination) noexcept
{
    const RasterStatus admission = Admission(device, false);
    if (admission != RasterStatus::Ready)
    {
        return admission;
    }
    if (FrameOpen() == false || GetRasterState().IsGraphExecuting == true)
    {
        return RasterStatus::InvalidState;
    }
    Record* effectOrNull = Resolve(upscaler, RasterKind::SpatialUpscaler);
    Record* inputOrNull = Resolve(source, RasterKind::Texture);
    Record* outputOrNull = Resolve(destination, RasterKind::Texture);
    if (effectOrNull == nullptr || inputOrNull == nullptr || outputOrNull == nullptr)
    {
        return RasterStatus::InvalidHandle;
    }
    constexpr usize SPATIAL_RESOURCE_COUNT = 3;
    const StaticArray<const Record*, SPATIAL_RESOURCE_COUNT> records{{effectOrNull, inputOrNull, outputOrNull}};
    for (const Record* record : records)
    {
        if (record->Status != RasterStatus::Ready)
        {
            return record->Status == RasterStatus::Pending ? RasterStatus::NotReady : record->Status;
        }
    }
    if (inputOrNull->TextureRevision == ~uint64{0} || outputOrNull->TextureRevision == ~uint64{0})
    {
        return RasterStatus::IdentityExhausted;
    }
    const SpatialUpscalerDescription& configuration = effectOrNull->SpatialUpscaler;
    const TextureDescription& input = inputOrNull->Texture;
    const TextureDescription& output = outputOrNull->Texture;
    const auto isCompatible = [](const TextureDescription& texture, uint32 width, uint32 height) noexcept {
        return texture.Width == width && texture.Height == height && texture.Format == RasterFormat::Rgba8Unorm &&
               texture.Dimension == TextureDimension::D2 && texture.DepthOrLayers == 1 && texture.MipLevels == 1 &&
               texture.SampleCount == 1;
    };
    if (source == destination || output.Attachment == false || outputOrNull->ExternalReads != 0 ||
        isCompatible(input, configuration.InputWidth, configuration.InputHeight) == false ||
        isCompatible(output, configuration.OutputWidth, configuration.OutputHeight) == false)
    {
        return RasterStatus::InvalidDescription;
    }
    const bool isDefined = input.Attachment == true ? (inputOrNull->InFrame == true ? inputOrNull->FrameColorDefined
                                                                                    : inputOrNull->ColorDefined)
                                                    : (inputOrNull->InitializedMips & 1U) != 0;
    if (isDefined == false)
    {
        return RasterStatus::InvalidState;
    }
    if (GetRasterState().DrawCount >= CurrentDeviceProfile().Raster.DrawsPerFrame)
    {
        return RasterStatus::CapacityExceeded;
    }
    const RasterStatus reservation = ReserveFrameSubmission();
    if (reservation != RasterStatus::Ready)
    {
        return reservation;
    }
    if (ClaimRasterFrame() == false)
    {
        return RasterStatus::InvalidState;
    }
    FrameRetain(RasterKind::SpatialUpscaler, RasterAccess::Slot(upscaler));
    FrameRetain(RasterKind::Texture, RasterAccess::Slot(source));
    FrameRetain(RasterKind::Texture, RasterAccess::Slot(destination));
    backend::RasterEndPass();
    GetRasterState().ShouldBeginRasterPassAfterSpatialUpscale = true;
    backend::RasterTextureBarrier(RasterAccess::Slot(source), RasterTextureUse::SampledBoth);
    backend::RasterTextureBarrier(RasterAccess::Slot(destination), RasterTextureUse::ColorAttachment);
    const RasterStatus status = backend::SpatialUpscaleEncode(RasterAccess::Slot(upscaler),
                                                              RasterAccess::Slot(source),
                                                              RasterAccess::Slot(destination));
    ++GetRasterState().DrawCount;
    inputOrNull->FrameTextureUse = RasterTextureUse::SampledBoth;
    outputOrNull->FrameTextureUse = RasterTextureUse::ColorAttachment;
    if (status == RasterStatus::Ready)
    {
        outputOrNull->FrameAttachmentState[0] = COLOR_DEFINED;
        outputOrNull->FrameColorDefined = true;
        outputOrNull->FrameDepthDefined = false;
        outputOrNull->FrameStencilDefined = false;
        backend::RasterTextureBarrier(RasterAccess::Slot(destination), RasterTextureUse::SampledBoth);
        outputOrNull->FrameTextureUse = RasterTextureUse::SampledBoth;
    }
    return status;
}
} // namespace ludus::graphics::rhi
