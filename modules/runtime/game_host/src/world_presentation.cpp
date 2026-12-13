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
/// Surface generation recorded with each submission: the presenter's primary surface. The presenter's
/// World frame number identifies the hosted image a viewport shows.
constexpr uint64 PRIMARY_SURFACE_GENERATION = 1;
/// Longest Stop waits for submitted GPU work before leaving its storage owned until process exit.
constexpr uint64 STOP_DRAIN_SECONDS = 5;
} // namespace

const char* GetRenderFrameLimitName(RenderFrameLimitKind limit) noexcept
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

const char* GetRenderFrameDeferralName(RenderFrameDeferral deferral) noexcept
{
    switch (deferral)
    {
        case RenderFrameDeferral::None:
            return "none";
        case RenderFrameDeferral::ReadyOccupied:
            return "ready occupied";
        case RenderFrameDeferral::SlotsOccupied:
            return "slots occupied";
        case RenderFrameDeferral::AdmissionOpen:
            return "admission open";
    }
    return "unknown";
}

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
                                           game_api::GameInstance& inoutInstance,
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
    const game_api::Status extracted = table.ExtractRenderFrame(&inoutInstance, &writer);
    RenderFrameView frame;
    if (mPool.EndExtraction(extracted, frame) != game_api::Status::Ok)
    {
        ++mCounters.Rejected;
        const RenderFrameRejection& rejection = mPool.GetLastRejection();
        mLastRejection =
        {
            .Source = WorldRejectionSource::Writer,
            .Identity = rejection.Identity,
            .Limit = rejection.Limit,
            .Requested = rejection.Requested,
            .Allowed = rejection.Allowed,
        };
        LUDUS_LOG_WARN(LOG_WORLD,
                       "snapshot {} rejected by the writer: status {}, {} requested {} of {}",
                       rejection.Identity.Sequence,
                       static_cast<uint32>(rejection.Status),
                       GetRenderFrameLimitName(rejection.Limit),
                       rejection.Requested,
                       rejection.Allowed);
        return WorldExtraction::Rejected;
    }
    mLastAdmission = mAdmission.Admit(frame, mCatalog);
    if (mLastAdmission.Status != FrameAdmissionStatus::Ready)
    {
        ++mCounters.Rejected;
        mLastRejection =
        {
            .Source = WorldRejectionSource::Admission,
            .Identity = frame.Identity,
            .Reason = mLastAdmission.Reason,
            .ResourceKey = mLastAdmission.ResourceKey,
            .ResourceKind = mLastAdmission.ResourceKind,
        };
        static_cast<void>(mPool.DiscardSealed(frame.Ticket));
        LUDUS_LOG_WARN(LOG_WORLD,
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

void WorldPresentation::applyNotice(const WorldFrameNotice& notice) noexcept
{
    SubmittedFrame* submittedOrNull = nullptr;
    for (SubmittedFrame& submitted : mSubmitted)
    {
        submittedOrNull = submitted.Frame == notice.Frame && notice.Frame != 0 ? &submitted : submittedOrNull;
    }
    if (submittedOrNull == nullptr)
    {
        // A duplicate or late notice for a frame whose slot already left the pool changes nothing.
        ++mCounters.Late;
        return;
    }
    SubmittedFrame& submitted = *submittedOrNull;
    const bool isProducerNotice =
        notice.Kind == WorldFrameNoticeKind::ProducerComplete || notice.Kind == WorldFrameNoticeKind::Discarded;
    if (isProducerNotice == true && submitted.IsProducerComplete == false)
    {
        submitted.IsProducerComplete = true;
        if (mPool.CompleteProducer(submitted.Ticket) == RenderFrameNotice::Applied)
        {
            ++mCounters.Completed;
        }
    }
    if (notice.Kind == WorldFrameNoticeKind::Presented &&
        mPool.AcknowledgePresentation(submitted.Ticket) == RenderFrameNotice::Applied)
    {
        ++mCounters.Presented;
    }
    const bool isConsumerNotice =
        notice.Kind == WorldFrameNoticeKind::Returned || notice.Kind == WorldFrameNoticeKind::Discarded;
    if (isConsumerNotice == true && submitted.IsReturned == false)
    {
        submitted.IsReturned = true;
        // A return without an earlier acknowledgement is the image's terminal discard.
        if (mPool.ReturnConsumer(submitted.Ticket) == RenderFrameNotice::Applied)
        {
            ++mCounters.Returned;
        }
    }
    if (notice.Kind == WorldFrameNoticeKind::Discarded)
    {
        ++mCounters.Unshown;
    }
    if (submitted.IsProducerComplete == true && submitted.IsReturned == true)
    {
        submitted = {};
    }
}

void WorldPresentation::applyNotices(FramePresenter* presenterOrNull) noexcept
{
    if (presenterOrNull == nullptr)
    {
        for (const SubmittedFrame& submitted : mSubmitted)
        {
            if (submitted.Frame != 0)
            {
                applyNotice({ .Kind = WorldFrameNoticeKind::Discarded, .Frame = submitted.Frame });
            }
        }
        return;
    }
    WorldFrameNotice notice;
    while (presenterOrNull->TakeWorldNotice(notice) == true)
    {
        applyNotice(notice);
    }
}

bool WorldPresentation::hasSubmissions() const noexcept
{
    bool hasSubmission = false;
    for (const SubmittedFrame& submitted : mSubmitted)
    {
        hasSubmission = hasSubmission || submitted.Frame != 0;
    }
    return hasSubmission;
}

RunResult WorldPresentation::Present(FramePresenter* presenterOrNull) noexcept
{
    if (mIsActive == false)
    {
        return RunResult::Ok;
    }
    applyNotices(presenterOrNull);
    if (presenterOrNull != nullptr && presenterOrNull->HasWorldTrackingFailed() == true)
    {
        // Without frame notices GameHost cannot tell which frame the viewport shows.
        LUDUS_LOG_ERROR(LOG_WORLD, "lost track of the World frames the viewport shows and returns");
        return RunResult::RenderingUnavailable;
    }
    if (mPool.CanSubmit() == false)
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
    uint64 worldFrame = 0;
    const RunResult result = presenterOrNull->SubmitWorld(meshes, drawable, submission, worldFrame);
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
            .FrameSequence = worldFrame,
        };
        SubmittedFrame* freeOrNull = nullptr;
        for (SubmittedFrame& submitted : mSubmitted)
        {
            freeOrNull = submitted.Frame == 0 ? &submitted : freeOrNull;
        }
        // Every submitted snapshot owns a slot, so a slot's entry is always free here.
        if (freeOrNull == nullptr || mPool.MarkSubmitted(frame.Ticket, presentation) == false)
        {
            return RunResult::Internal;
        }
        *freeOrNull = { .Ticket = frame.Ticket, .Frame = worldFrame };
        ++mCounters.Submitted;
        // The presenter may already know the frame's fate, for a window it shows itself.
        applyNotices(presenterOrNull);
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
    applyNotices(presenterOrNull);
    while (hasSubmissions() == true && isArmed == true && deadline.IsExpired(time::Now()) == false)
    {
        // The window keeps pumping, so the Editor's presentations and returns still arrive.
        if (presenterOrNull != nullptr)
        {
            static_cast<void>(presenterOrNull->Poll());
        }
        threading::YieldThread();
        applyNotices(presenterOrNull);
    }
    mIsActive = false;
    if (mPool.IsDrained() == false)
    {
        // Submitted work may still read slot storage and leased content: keep both until process exit.
        LUDUS_LOG_ERROR(LOG_WORLD, "World submissions were not returned before Stop; their storage stays owned");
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

const WorldRejection& WorldPresentation::GetLastRejection() const noexcept
{
    return mLastRejection;
}
} // namespace ludus::runtime::game_host
