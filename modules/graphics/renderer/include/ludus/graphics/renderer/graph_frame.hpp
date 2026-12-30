#pragma once

#include <ludus/foundation/base/pointer.hpp>
#include <ludus/foundation/base/types.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/graphics/renderer/graph_transfer.hpp>
#include <ludus/graphics/rhi/graph.h>
#include <ludus/graphics/rhi/rhi.h>

namespace ludus::graphics::renderer
{
namespace internal
{
class GraphFrameWorker;
}

/// One pass-local version. Uses are in topology order with the read before the write.
struct GraphFrameSlot final
{
    foundation::uint32 Copy = GRAPH_ABSENT;                             ///< Index in the schedule's Copies.
    foundation::uint32 Resource = GRAPH_ABSENT;                         ///< Logical resource.
    foundation::uint64 RowPitch = 0;                                    ///< Physical bytes per row.
    bool IsWritable = false;                                            ///< Only the pending output of this invocation.
    foundation::BorrowedView<const foundation::uint8> Read{nullptr, 0}; ///< CPU input, including row padding.
    foundation::BorrowedView<foundation::uint8> Write{nullptr, 0};      ///< Private CPU output.
    rhi::BufferHandle Buffer{};                                         ///< GPU buffer on this pass's device only.
    rhi::TextureHandle Texture{};                                       ///< GPU texture on this pass's device only.
};

/// Call-scoped bindings for a prepared kernel or built-in. Do not retain slots or submit GPU work here.
struct GraphFramePass final
{
    GraphFrameIdentity Frame{};                                       ///< Frozen view revisions and submission epoch.
    foundation::uint32 Pass = GRAPH_ABSENT;                           ///< Original ordinal.
    foundation::uint32 Owner = GRAPH_ABSENT;                          ///< Assigned executor.
    rhi::DeviceHandle Device{};                                       ///< Empty on the CPU.
    foundation::BorrowedView<const GraphFrameSlot> Slots{nullptr, 0}; ///< Only the versions used by this pass.
    void* ContextOrNull = nullptr;                                    ///< Caller-owned prepared state.
};

/// Finish the host pass before returning. False aborts the transaction. With CanOverlap,
/// this runs on a dedicated Foundation worker. Do not call the runner or RHI, wait on
/// another pass, or access mutable state shared with another executor from the worker.
using GraphHostKernel = bool (*)(const GraphFramePass& pass) noexcept;
/// Append a whole GPU operation to the supplied fresh ordered graph, including roots.
/// The runner compiles, submits and observes the graph. Return Ready only on success.
using GraphDeviceEncoder = rhi::RasterStatus (*)(const GraphFramePass& pass, rhi::OrderedGraph graph) noexcept;

/// A prepared implementation for one exact placement. Provide one host kernel, device encoder or
/// storage-only compute shader. Leave all three empty for a built-in export of an already local version.
struct GraphFrameProgram final
{
    GraphHostKernel RunOrNull = nullptr;                         ///< Prepared CPU kernel or built-in.
    GraphDeviceEncoder EncodeOrNull = nullptr;                   ///< Raster, ray or other ordered GPU operation.
    const rhi::RasterShaderDescription* ComputeOrNull = nullptr; ///< Storage bindings in slot order.
    GraphDispatchDimensions Groups{1, 1, 1};                     ///< Workgroup counts for a storage-only compute pass.
    rhi::SurfaceHandle Surface{};  ///< Required for GPU submission, including headless work.
    rhi::FrameTarget Target{};     ///< Logical extent. Intermediate passes must be offscreen.
    void* ContextOrNull = nullptr; ///< Kernel or encoder state, retained by the caller.
};

/// Progress of one admitted transaction. Only Committed changes the published versions.
enum class GraphFrameStatus : foundation::uint8
{
    Idle,              ///< No frame has started.
    Pending,           ///< Poll again on the device owner thread.
    Draining,          ///< Publication is disabled. Continue polling until submitted operations retire.
    Committed,         ///< All exports and history were published together.
    Invalid,           ///< Replan or repair the pass table, view or backing.
    Stale,             ///< A frame epoch, revision or history binding did not match.
    Capacity,          ///< Could not reserve the transaction.
    Cancelled,         ///< Submitted work retired without publication.
    DeviceLost,        ///< Recover the owner and explicitly admit a new frame.
    Failed,            ///< A pass, submission or transfer failed.
    WorkerUnavailable, ///< Concurrent host execution needs a native worker. Replan explicitly for serial execution.
};

/// Scope of a host-clock observation. A queue interval includes scheduling and polling latency.
enum class GraphFrameActivity : foundation::uint8
{
    None,   ///< No execution observed.
    Host,   ///< Kernel on the serial owner thread.
    Worker, ///< Kernel on the concurrent CPU worker.
    Queue,  ///< GPU execution request through observed retirement, not a device timestamp.
};

/// One pass interval in FoundationTime's monotonic clock domain. Zero means unobserved.
struct GraphFrameInterval final
{
    GraphFrameActivity Activity = GraphFrameActivity::None; ///< Built-in exports without a kernel stay empty.
    foundation::uint32 Owner = GRAPH_ABSENT;                ///< Index in the plan's executor inventory.
    foundation::uint64 StartNanoseconds = 0; ///< Immediately before invocation or accepted submission attempt.
    foundation::uint64 EndNanoseconds = 0;   ///< Kernel return or observation of queue completion.
};

/// Diagnostic retained through cancellation and drain.
struct GraphFrameReport final
{
    GraphFrameStatus Status = GraphFrameStatus::Idle; ///< Current progress.
    foundation::uint32 Pass = GRAPH_ABSENT;           ///< Last serviced or rejected pass, if known.
    foundation::uint32 Completed = 0;                 ///< Passes with all completion checks satisfied.
    foundation::uint32 Submissions = 0;               ///< Accepted GPU graphs.
    foundation::uint32 PeakInFlight = 0;              ///< Maximum simultaneous active pass slots including preparation.
    rhi::RasterStatus DeviceStatus = rhi::RasterStatus::Ready; ///< Last device error.
    GraphTransferReport Transfers{};                           ///< Actual copied bytes and transfer failures.
};

/// A borrowed committed lease. The caller keeps this backing immutable until replaced.
struct GraphPublishedCopy final
{
    GraphResidentCopy Version{};    ///< Resource, version, owner, revision, pitch and history flag.
    GraphTransferBinding Binding{}; ///< Read-only by contract after publication.
    rhi::DeviceHandle Device{};     ///< Exact producing session, empty for the host.
    /// Describe this version for the next admission. A lost or retired owner reports IsReady false.
    [[nodiscard]] GraphInputVersion DescribeInput() const noexcept;
};

/// Owner-thread coordination. A CanOverlap plan reserves one pass per executor and
/// one reusable worker for host kernels. Serial plans execute host kernels inline. Keep each schedule, kernel,
/// artifact, context and allocation alive through the last poll. Keep committed backing alive until the next commit or
/// destruction. Use distinct private writes, including on reset. Service between RHI frames.
class GraphFrameRunner final
{
public:
    /// Construct an idle runner.
    GraphFrameRunner() noexcept;
    /// Join any running host kernel and drop GPU notifications without publishing.
    /// Cancel and drain first if reusing storage.
    ~GraphFrameRunner() noexcept;
    /// Only one runner controls a pending frame.
    GraphFrameRunner(const GraphFrameRunner&) = delete;
    /// Publication and pending leases cannot be copied.
    GraphFrameRunner& operator=(const GraphFrameRunner&) = delete;

    /// Preflight before submission. Programs and bindings follow Passes and Copies, respectively.
    /// Rebind committed history by its exact version and storage. Use strictly increasing frame epochs.
    [[nodiscard]] GraphFrameStatus Begin(const GraphSchedule& schedule,
                                         foundation::BorrowedView<const GraphFrameProgram> programs,
                                         foundation::BorrowedView<const GraphTransferBinding> bindings) noexcept;
    /// Advance without waiting for the GPU. An older epoch is ignored. Changed inputs invalidate the attempt.
    [[nodiscard]] GraphFrameStatus Poll(const GraphFrameIdentity& current) noexcept;
    /// Stop new work. Keep polling while Draining. The last committed frame remains readable.
    [[nodiscard]] GraphFrameStatus Cancel() noexcept;
    /// Last attempt, independent of publication.
    [[nodiscard]] GraphFrameReport GetReport() const noexcept;
    /// Pass intervals by original ordinal for the latest attempt, valid until the next Begin.
    /// Worker intervals appear after the owner collects the callback. Queue intervals alone
    /// cannot prove GPU execution overlap. Read only on the owner thread between polls.
    [[nodiscard]] foundation::BorrowedView<const GraphFrameInterval> GetIntervals() const noexcept;
    /// Last fully committed frame, or zero before the first success.
    [[nodiscard]] GraphFrameIdentity GetCommittedFrame() const noexcept;
    /// Read all current history and export leases as one snapshot. Expires on successful publication.
    [[nodiscard]] foundation::BorrowedView<const GraphPublishedCopy> GetPublished() const noexcept;

private:
    struct Attempt;
    foundation::Array<GraphFrameInterval> mIntervals;
    foundation::core::UniquePtr<Attempt> mAttempt;
    foundation::core::UniquePtr<internal::GraphFrameWorker> mWorker;
    foundation::Array<GraphPublishedCopy> mPublished;
    foundation::Sha256Digest mIdentity{};
    GraphFrameIdentity mCommitted{};
    foundation::uint64 mLastAttempt = 0;
    GraphFrameReport mReport{};
    GraphFrameStatus stop(GraphFrameStatus reason) noexcept;
};
} // namespace ludus::graphics::renderer
