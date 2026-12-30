#pragma once

#include <ludus/foundation/base/pointer.hpp>
#include <ludus/foundation/base/types.h>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/graphics/renderer/graph_schedule.hpp>
#include <ludus/graphics/rhi/raster.h>

namespace ludus::graphics::renderer
{
/// Borrowed storage indexed by GraphSchedule::Copies. Supply exactly one backing for
/// each transferred endpoint. Keep it alive and exclusive until released or cancelled.
struct GraphTransferBinding final
{
    foundation::uint64 Generation = 0;                            ///< Session epoch matching the copy.
    foundation::BorrowedView<foundation::uint8> Host{nullptr, 0}; ///< CPU rows with the scheduled pitch.
    rhi::BufferHandle Buffer{};   ///< Word-aligned, byte-exact plane or records on this GPU.
    rhi::TextureHandle Texture{}; ///< Single-sampled RGBA8Unorm mip zero on this GPU.
};

/// Transfer outcomes. Busy and Pending permit another Poll without restarting.
enum class GraphTransferStatus : foundation::uint8
{
    Idle,        ///< No frame is bound.
    Ready,       ///< All required copies are ready. Passes can still be outstanding.
    Pending,     ///< Waiting for a producer, a serial slot or an owner completion.
    Busy,        ///< A bounded device ring is full. Retry after servicing that owner.
    Invalid,     ///< Check the binding, generation, storage size and alias assignments.
    Unsupported, ///< Supply a portable representation or co-locate the passes.
    Capacity,    ///< Staging reservation or allocation failed.
    DeviceLost,  ///< Reset the affected sessions and replan the frame.
    Failed,      ///< A device operation failed. Discard unpublished destinations.
    Cancelled,   ///< Pending notifications were released. Start a new frame.
};

/// Counters include accepted slices, even on a later cancellation.
struct GraphTransferReport final
{
    GraphTransferStatus Status = GraphTransferStatus::Idle;    ///< Most recent outcome.
    foundation::uint32 Copy = GRAPH_ABSENT;                    ///< Rejected endpoint or blocked destination.
    rhi::RasterStatus DeviceStatus = rhi::RasterStatus::Ready; ///< Detailed device result.
    foundation::uint64 LogicalBytes = 0;                       ///< Delivered unpadded bytes, counted once per replica.
    foundation::uint64 StagedBytes = 0; ///< Submitted ring bytes, including texture row padding and both legs.
    foundation::uint64 Readbacks = 0;   ///< Accepted readback slices.
    foundation::uint64 Uploads = 0;     ///< Accepted upload slices.
};

/// Between-frame owner-thread pump for one frozen graph. GPU destinations must be private
/// mutable storage, never the committed frame. A cancellation cannot undo a submitted write.
/// Destroy the queue before its devices, or cancel it while the devices are still available.
class GraphTransferQueue final
{
public:
    /// Construct an idle queue.
    GraphTransferQueue() noexcept;
    /// Drop outstanding notifications. RHI retains in-flight storage until safe.
    ~GraphTransferQueue() noexcept;
    /// Each pending ticket belongs to exactly one queue.
    GraphTransferQueue(const GraphTransferQueue&) = delete;
    /// Cancel outstanding work explicitly before binding another frame.
    GraphTransferQueue& operator=(const GraphTransferQueue&) = delete;

    /// Preflight every endpoint and reserve staging before submitting anything. The immutable
    /// schedule and backing storage must outlive the frame. Binding records are copied.
    /// Pass an empty view on a single-owner plan. Cancel before replacing a bound frame.
    [[nodiscard]] GraphTransferStatus Begin(const GraphSchedule& schedule,
                                            foundation::BorrowedView<const GraphTransferBinding> bindings) noexcept;
    /// Advance each active route by at most one request or completion. Never waits.
    /// After failure call Drain before reusing storage, as other routes may still be active.
    [[nodiscard]] GraphTransferStatus Poll() noexcept;
    /// Return whether dependencies and all incoming copies have completed.
    [[nodiscard]] bool IsReady(foundation::uint32 pass) const noexcept;
    /// Report an already observed pass. Use frame-local owner ordinals including transfer
    /// observations, never native submission tokens. Independent owners have separate sequences.
    [[nodiscard]] bool CompletePass(foundation::uint32 pass, GraphCompletion completion) noexcept;
    /// The highest observed ordinal on this executor, zero before its first event.
    [[nodiscard]] foundation::uint64 GetLastOrdinal(foundation::uint32 owner) const noexcept;
    /// The source is recorded as soon as the snapshot is complete, independently of upload.
    [[nodiscard]] GraphCopyProgress GetProgress(foundation::uint32 copy) const noexcept;
    /// True once readers and all outbound transfers have finished with this unretained copy.
    [[nodiscard]] bool CanRelease(foundation::uint32 copy) const noexcept;
    /// Require the exact frame, live sessions, finished copies and completed passes.
    [[nodiscard]] bool CanPublish(const GraphFrameIdentity& frame) const noexcept;
    /// Inspect failures and byte counts, including after cancellation.
    [[nodiscard]] GraphTransferReport GetReport() const noexcept;
    /// Stop issuing requests and discard pending results. Call until true before reusing backing.
    /// Poll and CompletePass cannot advance a draining frame.
    [[nodiscard]] bool Drain() noexcept;
    /// Invalidate the frame and release all tickets. Use a new frame epoch on retry.
    void Cancel() noexcept;

private:
    struct State;
    foundation::core::UniquePtr<State> mState;
    GraphTransferReport mReport{};
};
} // namespace ludus::graphics::renderer
