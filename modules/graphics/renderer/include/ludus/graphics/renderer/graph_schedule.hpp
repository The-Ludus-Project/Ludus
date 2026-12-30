#pragma once

#include <ludus/foundation/base/borrowed_view.hpp>
#include <ludus/foundation/base/types.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/containers/static_bit_set.hpp>
#include <ludus/foundation/hash/sha256.hpp>

#include <ludus/content/render_graph_format/plan.h>
#include <ludus/graphics/renderer/graph_executors.hpp>

namespace ludus::graphics::renderer
{
/// Index missing from a plan table, including a read or write that does not occur.
inline constexpr foundation::uint32 GRAPH_ABSENT = content::render_graph_format::ABSENT;
/// An invocation path or resource name. Bytes exclude the terminating zero.
using GraphName = foundation::BorrowedView<const char>;
/// Pass membership, by selected ordinal. Independent of the execution order.
using GraphPassSet = foundation::StaticBitSet<MAX_GRAPH_OPERATIONS>;

/// Exact data representations. Records are copied as bytes with the declared stride.
enum class GraphStorage : foundation::uint8
{
    Rgba8,        ///< Four normalized bytes.
    Rgba16Float,  ///< Four binary16 channels.
    Rgba32Float,  ///< Four binary32 channels.
    Depth32Float, ///< One binary32 depth sample.
    Records,      ///< Fixed stride bytes.
    Opaque,       ///< Local layout without a transfer route.
};

/// Format bit for an explicitly supported upload or readback route.
[[nodiscard]] constexpr foundation::uint32 GetGraphFormatBit(GraphStorage format) noexcept
{
    return format < GraphStorage::Opaque ? foundation::uint32{1} << static_cast<foundation::uint32>(format) : 0;
}

/// Immutable logical storage from the selected graph. Imports and history are distinct.
struct GraphStorageDescription final
{
    GraphName Name{nullptr, 0};                      ///< Stable resource path.
    GraphStorage Format = GraphStorage::Opaque;      ///< Exact texel or record representation.
    foundation::uint64 Width = 0;                    ///< Texels or records per row.
    foundation::uint64 Height = 1;                   ///< Row count.
    foundation::uint64 ElementBytes = 0;             ///< Exact byte width, including padding inside a record.
    bool IsInitialized = false;                      ///< Version zero starts defined locally.
    bool IsImported = false;                         ///< Requires an external version when read.
    bool IsHistory = false;                          ///< Retain previous and pending versions separately.
    foundation::uint32 ExportVersion = GRAPH_ABSENT; ///< Implicit output root on the writing owner.
    bool IsLocal = false;                            ///< All uses must share one owner, e.g. a presentation target.
};

/// A stable pass identity. A common nonempty group is indivisible.
struct GraphPassIdentity final
{
    GraphName Name{nullptr, 0};  ///< Full invocation path.
    GraphName Group{nullptr, 0}; ///< Co-location group, including a fused producer.
    bool IsOutput = false;       ///< Export or presentation retains its input until commit.
};

/// Explicit ordering, including side effects without a data edge.
struct GraphOrdering final
{
    foundation::uint32 Before = GRAPH_ABSENT; ///< Required predecessor.
    foundation::uint32 After = GRAPH_ABSENT;  ///< Dependent pass.
};

/// One use in the selected plan. Discard writes advance the version but cannot be read.
struct GraphVersionUse final
{
    foundation::uint32 Pass = GRAPH_ABSENT;     ///< Selected ordinal.
    foundation::uint32 Resource = GRAPH_ABSENT; ///< Logical storage index.
    foundation::uint32 Read = GRAPH_ABSENT;     ///< Exact input version.
    foundation::uint32 Write = GRAPH_ABSENT;    ///< New version, starting at one.
    bool IsStored = true;                       ///< Write produces defined contents.
};

/// Generated alongside the executor plan. All views are borrowed only during planning.
struct GraphTopology final
{
    foundation::Sha256Digest Identity{}; ///< Must match the eligible plan, including the resolved view.
    GraphName Configuration{nullptr, 0}; ///< Selected configuration.
    foundation::BorrowedView<const GraphPassIdentity> Passes{nullptr, 0};          ///< Original stable order.
    foundation::BorrowedView<const GraphOrdering> Order{nullptr, 0};               ///< Semantic dependencies.
    foundation::BorrowedView<const GraphStorageDescription> Resources{nullptr, 0}; ///< Logical storage.
    foundation::BorrowedView<const GraphVersionUse> Uses{nullptr, 0};              ///< Accesses in original pass order.
};

/// External assignment by exact path or group. Owner indices follow GraphEligibility.
struct GraphPin final
{
    GraphName Name{nullptr, 0};              ///< Stable name in the chosen namespace.
    foundation::uint32 Owner = GRAPH_ABSENT; ///< Explicitly allowed executor.
    bool IsGroup = false;                    ///< Match a group instead of a pass.
};

/// Transfer support and available storage after subtracting other live allocations.
struct GraphOwnerLimits final
{
    foundation::uint64 Generation = 0;      ///< Nonzero caller epoch, paired with the borrowed RHI session.
    foundation::uint64 Bytes = 0;           ///< Maximum live bytes including scratch and staging.
    foundation::uint64 RowAlignment = 1;    ///< Power of two for transfer and resident pitches.
    foundation::uint32 Uploads = 0;         ///< Supported exact upload formats.
    foundation::uint32 Readbacks = 0;       ///< Supported exact readback formats.
    foundation::uint32 Heap = GRAPH_ABSENT; ///< Optional shared budget index.
};

/// Ready input from a particular session. A history reset retains old storage through commit.
struct GraphInputVersion final
{
    foundation::uint32 Resource = GRAPH_ABSENT; ///< Imported or history resource.
    foundation::uint32 Owner = GRAPH_ABSENT;    ///< Source executor.
    foundation::uint64 Generation = 0;          ///< Must match the owner epoch.
    foundation::uint64 Revision = 0;            ///< Nonzero frozen content revision.
    foundation::uint64 RowPitch = 0;            ///< Exact resident row stride, including padding.
    bool IsReady = false;                       ///< Source completion has retired on its owner.
};

/// Frame constants. The selected plan identity already includes the view.
struct GraphFrameIdentity final
{
    foundation::uint64 Frame = 0;    ///< Unique submission epoch.
    foundation::uint64 Scene = 0;    ///< Frozen scene and camera revision.
    foundation::uint64 Settings = 0; ///< Frozen setting values.
    bool ShouldResetHistory = false; ///< Start fresh history without dropping the committed frame.
    /// Compare all frame inputs.
    [[nodiscard]] bool operator==(const GraphFrameIdentity&) const noexcept = default;
};

/// Placement and budget policy, consumed synchronously. No implicit fallback.
struct GraphScheduleRequest final
{
    GraphFrameIdentity Frame{};                     ///< Frame and source revisions.
    foundation::uint32 DefaultOwner = GRAPH_ABSENT; ///< Required for every unpinned group.
    bool CanOverlap = false;                        ///< Reserve for all unordered work, otherwise use serial lifetimes.
    foundation::BorrowedView<const GraphPin> Pins{nullptr, 0};              ///< Explicit hard assignments.
    foundation::BorrowedView<const GraphOwnerLimits> Owners{nullptr, 0};    ///< One per allowed executor.
    foundation::BorrowedView<const foundation::uint64> Heaps{nullptr, 0};   ///< Shared heap limits in bytes.
    foundation::uint64 StagingBytes = 0;                                    ///< Host transfer reservation limit.
    foundation::BorrowedView<const GraphInputVersion> Inputs{nullptr, 0};   ///< Frozen imports and prior history.
    foundation::BorrowedView<const foundation::uint64> Scratch{nullptr, 0}; ///< Optional bytes per pass.
    foundation::BorrowedView<const foundation::uint32> Aliases{
        nullptr,
        0}; ///< Optional allocation ID per resource, zero for private.
};

/// Rejection before submission. No failed plan replaces the previous schedule.
enum class GraphPlanError : foundation::uint8
{
    None,           ///< Accepted.
    InvalidPlan,    ///< Invalid or mismatched tables.
    StaleInventory, ///< Selected plan or owner changed.
    UnknownPin,     ///< Missing pass, group or owner.
    ConflictingPin, ///< Duplicate or incompatible assignment.
    Excluded,       ///< Executor cannot run this operation.
    Cycle,          ///< No feasible dependency order.
    Version,        ///< Read or write violates version order.
    MissingInput,   ///< Input unavailable on the current owner.
    LocalOnly,      ///< Resource requires co-location.
    Route,          ///< Exact transfer unavailable.
    Layout,         ///< Invalid storage description or pitch.
    Alias,          ///< Conflicting physical leases.
    Overflow,       ///< Arithmetic exceeded representable storage.
    Budget,         ///< Peak reservation exceeds a limit.
    Capacity,       ///< Allocation failed.
};

/// Map indices to names through the supplied topology and request.
struct GraphPlanFailure final
{
    GraphPlanError Error = GraphPlanError::None;     ///< Reason for rejection.
    foundation::uint32 Pass = GRAPH_ABSENT;          ///< Blocking pass.
    foundation::uint32 Resource = GRAPH_ABSENT;      ///< Blocking resource.
    foundation::uint32 Owner = GRAPH_ABSENT;         ///< Requested owner.
    foundation::uint32 Predecessor = GRAPH_ABSENT;   ///< Blocking dependency, if known.
    foundation::uint32 Pin = GRAPH_ABSENT;           ///< Blocking pin.
    GraphExclusion Exclusion = GraphExclusion::None; ///< Exact missing capability or artifact.
};

/// Return a static repair message for the failure.
[[nodiscard]] const char* GetGraphPlanRepair(GraphPlanError error) noexcept;

/// Cross-owner operations never share native handles.
enum class GraphRoute : foundation::uint8
{
    Local,    ///< No transfer.
    Upload,   ///< Host to device.
    Readback, ///< Device to host.
    Staged,   ///< Device to device through host staging.
};

/// A physical lease. One version may have a copy on several owners.
struct GraphResidentCopy final
{
    foundation::uint32 Resource = GRAPH_ABSENT; ///< Logical storage.
    foundation::uint32 Version = 0;             ///< Version zero is an input.
    foundation::uint32 Owner = GRAPH_ABSENT;    ///< Physical executor.
    foundation::uint32 Producer = GRAPH_ABSENT; ///< Writing pass, absent for inputs.
    foundation::uint32 Source = GRAPH_ABSENT;   ///< Source copy for an incoming transfer.
    GraphRoute Route = GraphRoute::Local;       ///< Transfer needed before first read.
    foundation::uint64 Generation = 0;          ///< Owner epoch.
    foundation::uint64 Revision = 0;            ///< Input revision or producing frame.
    GraphStorage Format = GraphStorage::Opaque; ///< Frozen representation.
    foundation::uint64 Width = 0;               ///< Elements per logical row.
    foundation::uint64 Height = 0;              ///< Logical rows.
    foundation::uint64 ElementBytes = 0;        ///< Exact stride.
    foundation::uint64 RowPitch = 0;            ///< Bytes per physical row.
    foundation::uint64 Bytes = 0;               ///< Resident allocation size.
    foundation::uint64 LogicalBytes = 0;        ///< Unpadded payload.
    foundation::uint64 StagingBytes = 0;        ///< Host staging charge.
    foundation::uint32 First = 0;               ///< First serial order slot using this allocation.
    foundation::uint32 Last = 0;                ///< Last serial order slot, inclusive.
    foundation::uint32 Alias = 0;               ///< Nonzero caller allocation ID, scoped to Owner.
    GraphPassSet Readers;                       ///< Every local consumer.
    GraphPassSet RemoteReaders;                 ///< Readers served by outbound transfers.
    bool IsRetained = false;                    ///< Remains live through frame publication.
    bool IsHistory = false;                     ///< Persistent storage, including a reset seed or pending update.
    bool IsPublished = false;                   ///< Current history or externally visible output after frame commit.
    bool IsPriorHistory = false;                ///< Committed history, including storage held across reset.
    bool IsDefined = true;                      ///< A discarded output cannot be read.
};

/// A selected operation and its join mask.
struct GraphScheduledPass final
{
    foundation::uint32 Owner = GRAPH_ABSENT; ///< Allowed executor index.
    bool IsOutput = false;                   ///< Consumes a final version for export or presentation.
    GraphPassSet Waits;                      ///< Direct predecessors, including storage hazards.
    foundation::uint64 Scratch = 0;          ///< Working storage in bytes.
};

/// Mapping in original use order.
struct GraphScheduledUse final
{
    foundation::uint32 Pass = GRAPH_ABSENT;   ///< Owner of this binding.
    foundation::uint32 Input = GRAPH_ABSENT;  ///< Local readable copy index.
    foundation::uint32 Output = GRAPH_ABSENT; ///< Distinct written copy index.
};

/// Live storage including scratch, staging and retained history.
struct GraphPeakStorage final
{
    foundation::StaticArray<foundation::uint64, MAX_GRAPH_EXECUTORS> Owners{}; ///< Per-owner peak bytes.
    foundation::StaticArray<foundation::uint64, MAX_GRAPH_EXECUTORS> Heaps{};  ///< Shared heap peak bytes.
    foundation::uint64 Staging = 0;                                            ///< Peak simultaneous host staging.
};

/// Frozen preflight result. Treat as immutable while tracking a frame.
struct GraphSchedule final
{
    foundation::Sha256Digest Digest{}; ///< Schedule identity, independent of pointer values.
    GraphFrameIdentity Frame{};        ///< Frozen frame inputs.
    foundation::StaticArray<foundation::uint64, MAX_GRAPH_EXECUTORS> Generations{}; ///< Bound owner epochs.
    GraphEligibility Inventory{};                 ///< Borrowed handles must outlive the schedule.
    bool CanOverlap = false;                      ///< Concurrency policy used for storage admission.
    foundation::Array<GraphScheduledPass> Passes; ///< In original pass order.
    foundation::Array<foundation::uint32> Order;  ///< Stable topological order.
    foundation::Array<GraphScheduledUse> Uses;    ///< Binding and version edges.
    foundation::Array<GraphResidentCopy> Copies;  ///< Includes transfers once per destination.
    GraphPeakStorage Peak{};                      ///< Checked reservation.
};

/// Resolve the requested placement against current executor generations. On failure only outFailure changes.
[[nodiscard]] bool PlanGraphSchedule(const GraphTopology& topology,
                                     const GraphEligibility& inventory,
                                     const GraphScheduleRequest& request,
                                     GraphSchedule& inoutSchedule,
                                     GraphPlanFailure& outFailure) noexcept;

/// Completion already observed on one owner. Ordinals on different owners are unrelated.
struct GraphCompletion final
{
    foundation::uint64 Frame = 0;            ///< Exact frame epoch.
    foundation::uint32 Owner = GRAPH_ABSENT; ///< Executor that retired the work.
    foundation::uint64 Generation = 0;       ///< Session epoch.
    foundation::uint64 Ordinal = 0;          ///< Nonzero local completion.
};

/// Per-copy readiness. Zero completion means pending, except for initial versions.
struct GraphCopyProgress final
{
    foundation::uint64 Completion = 0;       ///< Destination owner ordinal, or the ready input revision.
    foundation::uint64 SourceCompletion = 0; ///< Source ordinal for a completed cross-owner transfer.
};

/// One owner-thread frame. Keep the admitted schedule alive and immutable until retirement.
/// The caller observes device completions and rechecks owner liveness before releasing work.
class GraphResidency final
{
public:
    /// Begin with only the frozen inputs available. Failure preserves the prior tracking state.
    [[nodiscard]] bool Begin(const GraphSchedule& schedule) noexcept;
    /// A pass needs both predecessor completion and all local inputs.
    [[nodiscard]] bool IsReady(const GraphSchedule& schedule, foundation::uint32 pass) const noexcept;
    /// Mark the writes of a completed pass together. Reject stale or duplicate notifications.
    [[nodiscard]] bool
    CompletePass(const GraphSchedule& schedule, foundation::uint32 pass, GraphCompletion completion) noexcept;
    /// Accept a destination only after both owner completions. Does not submit or wait.
    [[nodiscard]] bool CompleteTransfer(const GraphSchedule& schedule,
                                        foundation::uint32 copy,
                                        GraphCompletion source,
                                        GraphCompletion destination) noexcept;
    /// Inspect a copy by index. Returns zeroes for a different schedule or unknown copy.
    [[nodiscard]] GraphCopyProgress GetProgress(const GraphSchedule& schedule, foundation::uint32 copy) const noexcept;
    /// Storage may be reused only after every reader and outbound copy has retired.
    [[nodiscard]] bool CanRelease(const GraphSchedule& schedule, foundation::uint32 copy) const noexcept;
    /// Require all work and the frozen frame identity before committing outputs and history.
    [[nodiscard]] bool CanPublish(const GraphSchedule& schedule, const GraphFrameIdentity& frame) const noexcept;

private:
    foundation::Sha256Digest mDigest{};
    GraphPassSet mCompleted;
    foundation::Array<GraphCopyProgress> mProgress;
};
} // namespace ludus::graphics::renderer
