#pragma once
#include "internal/measurement.h"
#include "internal/raster.h"
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/graphics/rhi/device.h>
#include <ludus/graphics/rhi/gpu_scope.h>
#include <ludus/graphics/rhi/graph.h>
#include <ludus/graphics/rhi/native_interop.h>
namespace ludus::graphics::rhi::reference
{
/// Native annotation call observed by the reference backend.
enum class AnnotationEvent : foundation::uint8
{
    BeginScope,
    EndScope,
    BeginPassLabel,
    EndPassLabel,
    /// A scope region ended by frame submission rather than by its owner.
    CloseScope,
    /// A native object name applied, or cleared when Name is empty.
    NameObject,
};
/// One journal entry; Name is empty for end events.
struct Annotation final
{
    AnnotationEvent Event = AnnotationEvent::BeginScope;
    internal::RasterKind Kind = internal::RasterKind::Buffer;
    foundation::usize Slot = 0;
    foundation::StaticArray<char, GPU_SCOPE_NAME_BYTES> Name{};
    /// NameObject only: the label of a texture's depth backing, truncated to this capacity.
    foundation::StaticArray<char, GPU_SCOPE_NAME_BYTES> DepthName{};
};
inline constexpr foundation::usize ANNOTATION_JOURNAL_CAPACITY = 128;
inline foundation::StaticArray<Annotation, ANNOTATION_JOURNAL_CAPACITY> Annotations{};
inline foundation::usize AnnotationCount = 0;
/// Pass labels currently open, so a test can check they close before their pass.
inline foundation::uint32 OpenPassLabels = 0;
/// Raster passes ended while a pass label was still open; native encoders forbid this.
inline foundation::usize PassLabelsOpenAtPassEnd = 0;
/// Close open scopes as a native backend does before submitting its frame.
void CloseAnnotationScopes() noexcept;
/// Append an entry; a full journal drops further entries.
void RecordAnnotation(AnnotationEvent event,
                      const char* nameOrNull,
                      internal::RasterKind kind,
                      foundation::usize slot) noexcept;
void RecordAnnotation(AnnotationEvent event, const char* nameOrNull) noexcept;
inline bool NativeAvailable = true;
inline bool NativePending = false;
inline bool NativeLost = false;
inline RasterStatus NativePublishResult = RasterStatus::Ready;
inline foundation::usize NativePublications = 0;
inline foundation::usize NativeReleases = 0;
inline foundation::usize NativeRetirements = 0;
inline internal::StorageTable<bool> NativeReadReleased;
inline foundation::uint32 NativeObjects[4]{};
inline GpuTiming Timing;
inline foundation::uint32 TimingLossToken = 0;
inline RasterStatus TimingAdmission = RasterStatus::Ready;
inline bool AllocationAvailable = true;
inline foundation::uint64 AllocationBytes = 128;
inline bool ProfileAvailable = true;
inline bool HdrAvailable = true;
/// Reported as RasterCapabilities::HasLineFill; read when a device is created.
inline bool HasLineFill = true;
inline bool ComputeAvailable = true;
/// Replaces the default R12b raster-storage profile when HasRasterStorageOverride is true.
inline bool HasRasterStorageOverride = false;
inline RasterStorageCapabilities RasterStorageOverride;
/// Replaces the default R12a indirect profile when HasIndirectOverride is true.
inline bool HasIndirectOverride = false;
inline IndirectCapabilities IndirectOverride;
/// Most recent texture state requested from the backend barrier hook.
inline RasterTextureUse LastTextureUse = RasterTextureUse::Undefined;
inline bool IsSpatialUpscaleAvailable = false;
inline foundation::usize SpatialUpscaleEncodes = 0;
inline foundation::StaticArray<bool, RASTER_FORMAT_COUNT> FormatUnavailable{};
inline bool FormatBlendUnavailable = false;
inline bool OverrideRasterLimits = false;
inline bool HasBindingLimitOverride = false;
inline BindingCapabilities BindingLimitOverride;
inline RasterCapabilities RasterLimitOverride;
inline foundation::usize Dispatches = 0;
inline RasterStatus ComputeResult = RasterStatus::Ready;
inline RasterStatus Next = RasterStatus::Ready;
inline RasterStatus Submission = RasterStatus::Ready;
inline foundation::uint32 LastRequest = 0;
inline internal::StorageArray<foundation::uint32> PendingRequests;
inline foundation::usize PendingCount = 0;
inline foundation::uint32 LossOnCompletion = 0;
inline foundation::uint64 Submitted = 0;
inline foundation::uint64 Completed = 0;
/// Optional per-owner progress for multi-session submission and loss tests.
struct OwnerProgress final
{
    foundation::uint64 Submitted = 0;
    foundation::uint64 Completed = 0;
};
inline foundation::usize OwnerLimit = 1;
inline foundation::StaticArray<OwnerProgress, MAX_DEVICE_OWNERS> Owners{};
inline foundation::usize CompletionPolls = 0;
// The next poll reports the current progress, then the GPU finishes all submitted work.
inline bool ShouldCompleteAfterPoll = false;
inline foundation::usize Creates[static_cast<foundation::usize>(internal::RasterKind::Count)]{};
inline foundation::usize Destroys[static_cast<foundation::usize>(internal::RasterKind::Count)]{};
inline foundation::usize Draws = 0;
inline foundation::usize Passes = 0;
inline foundation::usize Barriers = 0;
inline RasterStatus PassStart = RasterStatus::Ready;
/// Result of every encoded draw; a failure faults the raster session as a native draw does.
inline RasterStatus DrawResult = RasterStatus::Ready;
inline RasterStatus PassPrepare = RasterStatus::Ready;
inline internal::RasterPacket Packet;
inline internal::ComputePacket DispatchPacket;
inline internal::RasterPassInfo Pass;
inline internal::StorageTable<internal::RasterPipelineInfo> Pipelines;
inline internal::StorageTable<foundation::Array<foundation::uint8>> BufferBytes;
inline internal::StorageTable<foundation::usize> BufferSizes;
/// Result of every WriteIdleBuffer that the services admit; other than Ready, no byte changes.
inline RasterStatus BufferWriteStatus = RasterStatus::Ready;
/// Admitted WriteIdleBuffer calls and the bytes they wrote.
inline foundation::usize BufferWrites = 0;
inline foundation::usize BufferWriteBytes = 0;
inline internal::StorageTable<foundation::Array<foundation::uint8>> TextureBytes;
inline internal::StorageTable<TextureDescription> TextureDescriptions;
inline foundation::uint8 ReadbackBytes[internal::LIFETIME_TRANSFERS][internal::LIFETIME_TRANSFER_BYTES]{};
inline RasterStatus Transfers[2][internal::LIFETIME_TRANSFERS];
inline bool TransferOccupied[2][internal::LIFETIME_TRANSFERS]{};
inline bool RetainTransfersOnReset = false;
inline RasterStatus TransferStart = RasterStatus::Ready;
inline RasterStatus ReadbackCopy = RasterStatus::Ready;
inline foundation::usize Discards = 0;
inline foundation::usize Copies = 0;
/// R16a/R17a reference ray profile. Unavailable by default, like the browser and D3D12 backends,
/// so unsupported-target admission stays the default; tests opt in to the static-triangle profile.
inline bool IsRayAvailable = false;
/// Initial status of each BLAS/TLAS build: Pending until RayBuildPoll reports completion, or Ready.
inline RasterStatus RayBuildResult = RasterStatus::Pending;
/// Polled status of a Pending build; Ready completes it, Failed reports a failed native build.
inline RasterStatus RayBuildPoll = RasterStatus::Pending;
/// Resident and scratch bytes reported for each geometry and scene build.
inline foundation::usize RayResidentBytes = 0;
inline foundation::usize RayScratchBytes = 0;
/// R16b refits and compacted copies the services handed to the backend, so tests can
/// check that only admitted operations reach it.
inline foundation::usize RayGeometryUpdates = 0;
inline foundation::usize RaySceneUpdates = 0;
inline foundation::usize RayCompactions = 0;
/// Resident bytes of a compacted copy; a value above the request budget is rejected.
inline foundation::usize RayCompactedBytes = 0;
/// R15b reference queue domains: unavailable by default, like the Vulkan, D3D12 and browser
/// backends. When available, a requested session reports QueueTopology::SeparateQueue.
inline bool IsAsyncQueueAvailable = false;
/// Result of the next queue program start; a failure faults the raster session.
inline RasterStatus QueueBeginResult = RasterStatus::Ready;
/// One reference queue-program call or a dispatch encoded on the selected queue.
enum class QueueEventKind : foundation::uint8
{
    Begin,
    Signal,
    Wait,
    Dispatch,
    End,
};
/// Journal entry of the reference queue program.
struct QueueEvent final
{
    QueueEventKind Kind = QueueEventKind::Begin;
    /// Queue the command went to; for Wait, the waiting queue.
    GraphQueue Queue = GraphQueue::Direct;
    /// Signal: the last pass before it. Wait: the pass after it. Otherwise GRAPH_EXTERNAL_INDEX.
    foundation::uint32 Pass = GRAPH_EXTERNAL_INDEX;
    /// Signal: the value issued. Wait: the awaited value of the other queue's event.
    foundation::uint64 Value = 0;
};
inline constexpr foundation::usize QUEUE_JOURNAL_CAPACITY = 64;
inline foundation::StaticArray<QueueEvent, QUEUE_JOURNAL_CAPACITY> QueueEvents{};
inline foundation::usize QueueEventCount = 0;
/// Queue the next dispatch encodes on; Direct outside a program.
inline GraphQueue SelectedQueue = GraphQueue::Direct;
inline bool IsQueueProgramActive = false;
/// Last value each reference queue's event issued, indexed by GraphQueue.
inline foundation::StaticArray<foundation::uint64, 2> QueueValues{};
/// Reset every reference counter, including the annotation journal.
void Reset() noexcept;
} // namespace ludus::graphics::rhi::reference
