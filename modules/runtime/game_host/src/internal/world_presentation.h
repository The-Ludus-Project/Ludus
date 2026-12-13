#pragma once

// Hosted World presentation of one Play session (ADR 0028). Owns the prepared content catalog,
// the three-slot RenderFrame pool and renderer admission, and moves each snapshot from the
// module's extraction through admission and submission to its producer completion and consumer
// return. Every call returns without waiting for a slot, preparation or the GPU.

#include <ludus/foundation/base/types.h>

#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/runtime/game_api/api.h>
#include <ludus/runtime/game_host/host.h>

#include "internal/frame_admission.h"
#include "internal/hosted_frame_tracker.h"
#include "internal/prepared_world.h"
#include "internal/render_frame_pool.h"

namespace ludus::runtime::game_host
{
class FramePresenter;

/// What the last extraction opportunity did.
enum class WorldExtraction : foundation::uint8
{
    None = 0,     // The module does not present Worlds, or the session is not drawing.
    Deferred = 1, // No capacity; extraction was not invoked.
    Rejected = 2, // The writer or Renderer admission rejected the candidate.
    Accepted = 3  // A snapshot became the Ready drawable.
};

/// Counters of one session, for diagnostics and acceptance traces.
struct WorldPresentationCounters final
{
    foundation::uint64 Attempts = 0;    // Extraction calls the module received.
    foundation::uint64 Accepted = 0;    // Snapshots Renderer admitted.
    foundation::uint64 Rejected = 0;    // Writer or admission rejections.
    foundation::uint64 Submitted = 0;   // Snapshots submitted to the device.
    foundation::uint64 Discarded = 0;   // Ready snapshots discarded without submission.
    foundation::uint64 Completed = 0;   // Producer completions matched to their slot.
    foundation::uint64 Presented = 0;   // Viewport presentation acknowledgements matched to their slot.
    foundation::uint64 Returned = 0;    // Consumer returns matched to their slot, shown or not.
    foundation::uint64 Unshown = 0;     // Submitted snapshots whose image was never shown.
    foundation::uint64 Late = 0;        // Notices that named no submitted frame of this session.
    foundation::uint64 FrameErrors = 0; // Permanent frame errors after admission.
};

/// Drives hosted World presentation for one HostSession. Loop-thread only.
class WorldPresentation final
{
public:
    WorldPresentation() noexcept = default;
    ~WorldPresentation() noexcept;
    WorldPresentation(const WorldPresentation&) = delete;
    WorldPresentation& operator=(const WorldPresentation&) = delete;

    /// Decode the prepared World and reserve the snapshot slots. Empty bytes reserve slots without content.
    /// @return Ok, BadArguments for an unreadable or unsupported snapshot, or Internal when slots cannot be reserved.
    [[nodiscard]] RunResult Start(foundation::BorrowedView<const foundation::uint8> preparedWorld,
                                  foundation::uint64 session) noexcept;
    /// Whether Start reserved the slots and Stop has not run.
    [[nodiscard]] bool IsActive() const noexcept;
    /// Offer the module one extraction opportunity and admit its snapshot.
    [[nodiscard]] WorldExtraction Extract(const game_api::GameApiTable& table,
                                          game_api::GameInstance& inoutInstance,
                                          foundation::uint64 moduleGeneration) noexcept;
    /// Apply the presenter's frame notices, then submit the Ready snapshot through presenterOrNull once the
    /// previous submission has a viewport decision. A headless session discards the Ready snapshot instead.
    /// Returns Ok unless the device or surface is lost.
    [[nodiscard]] RunResult Present(FramePresenter* presenterOrNull) noexcept;
    /// Discard Ready snapshots of module generations older than activeGeneration, at reload commit.
    void RevokeModule(foundation::uint64 activeGeneration) noexcept;
    /// Close admission, discard unsubmitted snapshots and drain submissions through presenterOrNull: their
    /// producer completions and the viewport's returns.
    /// @return False when a submission was still owned at the deadline; its storage stays owned.
    [[nodiscard]] bool Stop(FramePresenter* presenterOrNull) noexcept;

    [[nodiscard]] const RenderFramePool& GetPool() const noexcept;
    [[nodiscard]] const PreparedWorldCatalog& GetCatalog() const noexcept;
    [[nodiscard]] const FrameAdmissionResult& GetLastAdmission() const noexcept;
    [[nodiscard]] const WorldPresentationCounters& GetCounters() const noexcept;

private:
    static void releaseLease(void* contextOrNull,
                             const RenderFrameTicket& ticket,
                             const RenderFrameIdentity& identity,
                             foundation::uint64 leaseSet) noexcept;
    struct SubmittedFrame final
    {
        RenderFrameTicket Ticket;
        foundation::uint64 Frame = 0; // The presenter's World frame number; zero for a free entry.
        bool IsProducerComplete = false;
        bool IsReturned = false;
    };

    // Apply every waiting notice; without a presenter, every submission is treated as finished.
    void applyNotices(FramePresenter* presenterOrNull) noexcept;
    void applyNotice(const WorldFrameNotice& notice) noexcept;
    [[nodiscard]] bool hasSubmissions() const noexcept;

    PreparedWorldCatalog mCatalog;
    RenderFramePool mPool;
    FrameAdmission mAdmission;
    FrameAdmissionResult mLastAdmission;
    WorldPresentationCounters mCounters;
    foundation::StaticArray<SubmittedFrame, RENDER_FRAME_SLOT_COUNT> mSubmitted{};
    bool mIsActive = false;
    bool mIsPinned = false;
};
} // namespace ludus::runtime::game_host
