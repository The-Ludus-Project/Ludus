#include "internal/world_presentation.h"

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/logging/log_format.hpp>
#include <ludus/foundation/threading/thread.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/foundation/time/timers.hpp>

#include "internal/frame_presenter.h"

namespace ludus::runtime::game_host
{
using namespace ludus::foundation;

namespace
{
LUDUS_DEFINE_LOG_CATEGORY(LOG_WORLD, "GameHostWorld");
/// Surface generation of a presenter's primary window surface. Hosted surface generations replace it.
constexpr uint64 PRIMARY_SURFACE_GENERATION = 1;
/// Longest Stop waits for submitted GPU work before leaving its storage owned until process exit.
constexpr uint64 STOP_DRAIN_SECONDS = 5;

const char* GetLimitName(RenderFrameLimitKind limit) noexcept
{
    switch (limit)
    {
        case RenderFrameLimitKind::None:
            return "none";
        case RenderFrameLimitKind::Cameras:
            return "cameras";
        case RenderFrameLimitKind::Draws:
            return "draws";
        case RenderFrameLimitKind::Lights:
            return "lights";
        case RenderFrameLimitKind::Resources:
            return "resources";
        case RenderFrameLimitKind::PayloadBytes:
            return "payload bytes";
    }
    return "unknown";
}
} // namespace

WorldPresentation::~WorldPresentation() noexcept
{
    if (mIsActive == true)
    {
        static_cast<void>(Stop(nullptr));
    }
}

RunResult WorldPresentation::Start(BorrowedView<const uint8> preparedWorld, uint64 session) noexcept
{
    if (mIsActive == true)
    {
        return RunResult::Internal;
    }
    if (preparedWorld.GetSize() != 0)
    {
        const PreparedWorldLoad loaded = mCatalog.Load(preparedWorld);
        if (loaded != PreparedWorldLoad::Ok)
        {
            LUDUS_LOG_ERROR(LOG_WORLD,
                            loaded == PreparedWorldLoad::UnsupportedRenderer
                                ? "the prepared World targets a renderer other than Raster; prepare it for Raster"
                                : "the prepared World is unreadable; prepare the World again");
            return loaded == PreparedWorldLoad::OutOfMemory ? RunResult::Internal : RunResult::BadArguments;
        }
    }
    const RenderFrameLeaseObserver observer
    {
        .ContextOrNull = this,
        .ReleaseOrNull = &WorldPresentation::releaseLease,
    };
    if (mPool.Reserve(game_api::RenderFrameLimits{}, session, observer) == false)
    {
        mCatalog.Clear();
        return RunResult::Internal;
    }
    mIsActive = true;
    return RunResult::Ok;
}

bool WorldPresentation::IsActive() const noexcept
{
    return mIsActive;
}

void WorldPresentation::releaseLease(void* contextOrNull,
                                     const RenderFrameTicket& ticket,
                                     const RenderFrameIdentity& identity,
                                     uint64 leaseSet) noexcept
{
    static_cast<void>(ticket);
    static_cast<void>(identity);
    WorldPresentation& world = *static_cast<WorldPresentation*>(contextOrNull);
    if (leaseSet != 0)
    {
        world.mCatalog.ReleaseLease(leaseSet);
    }
}

WorldExtraction WorldPresentation::Extract(const game_api::GameApiTable& table,
                                           game_api::GameInstance& instance,
                                           uint64 moduleGeneration) noexcept
{
    if (mIsActive == false || table.ExtractRenderFrame == nullptr)
    {
        return WorldExtraction::None;
    }
    game_api::RenderFrameWriter writer;
    const RenderFrameOffer offer = mPool.BeginExtraction(moduleGeneration, mCatalog.GetCurrentGeneration(), writer);
    if (offer != RenderFrameOffer::Opened)
    {
        return offer == RenderFrameOffer::Deferred ? WorldExtraction::Deferred : WorldExtraction::None;
    }
    ++mCounters.Attempts;
    const game_api::Status extracted = table.ExtractRenderFrame(&instance, &writer);
    RenderFrameView frame;
    if (mPool.EndExtraction(extracted, frame) != game_api::Status::Ok)
    {
        ++mCounters.Rejected;
        const RenderFrameRejection& rejection = mPool.GetLastRejection();
        LUDUS_LOG_WARNING(LOG_WORLD,
                          "snapshot {} rejected by the writer: status {}, {} requested {} of {}",
                          rejection.Identity.Sequence,
                          static_cast<uint32>(rejection.Status),
                          GetLimitName(rejection.Limit),
                          rejection.Requested,
                          rejection.Allowed);
        return WorldExtraction::Rejected;
    }
    mLastAdmission = mAdmission.Admit(frame, mCatalog);
    if (mLastAdmission.Status != FrameAdmissionStatus::Ready)
    {
        ++mCounters.Rejected;
        static_cast<void>(mPool.DiscardSealed(frame.Ticket));
        LUDUS_LOG_WARNING(LOG_WORLD,
                          "snapshot {} rejected by Renderer admission: {} at record {}, resource key {} kind {}",
                          frame.Identity.Sequence,
                          GetFrameRejectionName(mLastAdmission.Reason),
                          mLastAdmission.RecordIndex,
                          mLastAdmission.ResourceKey,
                          mLastAdmission.ResourceKind);
        return WorldExtraction::Rejected;
    }
    const uint64 leaseSet = mAdmission.GetDrawable(frame.Ticket.Slot).ContentGeneration;
    if (mPool.AcceptSealed(frame.Ticket, leaseSet) == false)
    {
        // The pool refused ownership, so the lease Admit took returns here.
        if (leaseSet != 0)
        {
            mCatalog.ReleaseLease(leaseSet);
        }
        ++mCounters.Rejected;
        return WorldExtraction::Rejected;
    }
    ++mCounters.Accepted;
    return WorldExtraction::Accepted;
}

void WorldPresentation::retireSubmission(FramePresenter* presenterOrNull) noexcept
{
    if (mHasInFlight == false || (presenterOrNull != nullptr && presenterOrNull->IsWorldProducerIdle() == false))
    {
        return;
    }
    // A window has no separate viewport consumer: the presenter's own submission composed the image,
    // so the consumer is done with it when the producer finishes.
    if (mPool.CompleteProducer(mInFlight) == RenderFrameNotice::Applied)
    {
        ++mCounters.Completed;
    }
    static_cast<void>(mPool.ReturnConsumer(mInFlight));
    mHasInFlight = false;
}

RunResult WorldPresentation::Present(FramePresenter* presenterOrNull) noexcept
{
    if (mIsActive == false)
    {
        return RunResult::Ok;
    }
    retireSubmission(presenterOrNull);
    if (mPool.CanSubmit() == false || mHasInFlight == true)
    {
        return RunResult::Ok;
    }
    RenderFrameView frame;
    if (mPool.GetReady(frame) == false)
    {
        return RunResult::Ok;
    }
    if (presenterOrNull == nullptr || presenterOrNull->Windowed() == false)
    {
        // The headless profile acquires no graphics resources: a Ready snapshot ends as a terminal discard.
        static_cast<void>(mPool.DiscardReady(frame.Ticket));
        ++mCounters.Discarded;
        return RunResult::Ok;
    }
    const WorldDrawable& drawable = mAdmission.GetDrawable(frame.Ticket.Slot);
    const PreparedWorldContent* contentOrNull = mCatalog.FindOrNull(drawable.ContentGeneration);
    const BorrowedView<const graphics::renderer::RenderGraphMesh> meshes =
        contentOrNull != nullptr ? contentOrNull->Meshes.AsView()
                                 : BorrowedView<const graphics::renderer::RenderGraphMesh>{};
    WorldSubmission submission = WorldSubmission::Waiting;
    const RunResult result = presenterOrNull->SubmitWorld(meshes, drawable, submission);
    if (result != RunResult::Ok)
    {
        return result;
    }
    if (submission == WorldSubmission::Failed)
    {
        // A permanent frame error keeps the previous image; the next valid snapshot can replace it.
        ++mCounters.FrameErrors;
        static_cast<void>(mPool.DiscardReady(frame.Ticket));
        return RunResult::Ok;
    }
    if (submission == WorldSubmission::Submitted)
    {
        const RenderFramePresentation presentation
        {
            .SurfaceGeneration = PRIMARY_SURFACE_GENERATION,
            .FrameSequence = ++mFrameSequence,
        };
        if (mPool.MarkSubmitted(frame.Ticket, presentation) == false)
        {
            return RunResult::Internal;
        }
        // The window's presentation is the presenter's own submission.
        static_cast<void>(mPool.AcknowledgePresentation(frame.Ticket));
        mInFlight = frame.Ticket;
        mHasInFlight = true;
        ++mCounters.Submitted;
    }
    return RunResult::Ok;
}

void WorldPresentation::RevokeModule(uint64 activeGeneration) noexcept
{
    if (mIsActive == true && mPool.RevokeModule(activeGeneration) == true)
    {
        ++mCounters.Discarded;
    }
}

bool WorldPresentation::Stop(FramePresenter* presenterOrNull) noexcept
{
    if (mIsActive == false)
    {
        return mIsPinned == false;
    }
    mPool.CloseAdmission();
    time::Deadline deadline;
    const bool isArmed = deadline.Arm(time::Now(), time::Seconds(STOP_DRAIN_SECONDS)) == time::TimeStatus::Ok;
    retireSubmission(presenterOrNull);
    while (mHasInFlight == true && isArmed == true && deadline.IsExpired(time::Now()) == false)
    {
        threading::YieldThread();
        retireSubmission(presenterOrNull);
    }
    mIsActive = false;
    if (mPool.IsDrained() == false)
    {
        // Submitted work may still read slot storage and leased content: keep both until process exit.
        LUDUS_LOG_ERROR(LOG_WORLD, "World submissions did not finish before Stop; their storage stays owned");
        mIsPinned = true;
        return false;
    }
    mPool.Release();
    mCatalog.Clear();
    return true;
}

const RenderFramePool& WorldPresentation::GetPool() const noexcept
{
    return mPool;
}

const PreparedWorldCatalog& WorldPresentation::GetCatalog() const noexcept
{
    return mCatalog;
}

const FrameAdmissionResult& WorldPresentation::GetLastAdmission() const noexcept
{
    return mLastAdmission;
}

const WorldPresentationCounters& WorldPresentation::GetCounters() const noexcept
{
    return mCounters;
}
} // namespace ludus::runtime::game_host
