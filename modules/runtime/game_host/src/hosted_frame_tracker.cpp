#include "internal/hosted_frame_tracker.h"

namespace ludus::runtime::game_host
{
using namespace ludus::foundation;

bool HostedFrameTracker::Start(platform::HostedSurfaceChannel* channelOrNull) noexcept
{
    Reset();
    if (channelOrNull != nullptr && channelOrNull->TrackFrames() == false)
    {
        return false;
    }
    mChannelOrNull = channelOrNull;
    mIsHosted = channelOrNull != nullptr;
    return true;
}

void HostedFrameTracker::Reset() noexcept
{
    *this = HostedFrameTracker{};
}

bool HostedFrameTracker::RecordSubmission(uint64 frame, bool isHostedSubmission) noexcept
{
    if (mIsHosted == true && isHostedSubmission == true && mIsChannelLost == false)
    {
        if (mUnannouncedCount == MAX_TRACKED_SUBMISSIONS)
        {
            mHasFailed = true;
            return false;
        }
        mUnannounced[(mUnannouncedFirst + mUnannouncedCount) % MAX_TRACKED_SUBMISSIONS] = frame;
        ++mUnannouncedCount;
        return true;
    }
    if (frame == 0)
    {
        return true;
    }
    if (mLocalCount == MAX_TRACKED_SUBMISSIONS)
    {
        mHasFailed = true;
        return false;
    }
    // A window the presenter shows itself presents the frame at its own submission. A hosted frame
    // the device never handed to the surface is never shown.
    const bool isShown = mIsHosted == false;
    mLocal[mLocalCount] = frame;
    mIsLocalShown[mLocalCount] = isShown;
    ++mLocalCount;
    if (isShown == true)
    {
        push(WorldFrameNoticeKind::Presented, frame);
    }
    return true;
}

void HostedFrameTracker::Poll(bool isProducerIdle) noexcept
{
    if (mIsHosted == true && mIsChannelLost == false && mHasFailed == false)
    {
        while (mNoticeCount < MAX_WORLD_FRAME_NOTICES && mHasFailed == false)
        {
            platform::HostedFrameNotice notice;
            const platform::HostedSurfaceStatus status = mChannelOrNull->TakeFrameNotice(notice);
            if (status == platform::HostedSurfaceStatus::Ok)
            {
                apply(notice);
                continue;
            }
            mIsChannelLost = status == platform::HostedSurfaceStatus::Disconnected;
            mHasFailed = mHasFailed == true || status == platform::HostedSurfaceStatus::Unavailable ||
                         status == platform::HostedSurfaceStatus::InvalidArgument;
            break;
        }
    }
    if (mIsChannelLost == true || mHasFailed == true)
    {
        // The Editor ends its reads before it closes the channel, so a lost consumer holds no image.
        for (AnnouncedFrame& announced : mAnnounced)
        {
            if (announced.Frame != 0 && mNoticeCount < MAX_WORLD_FRAME_NOTICES)
            {
                push(WorldFrameNoticeKind::Returned, announced.Frame);
                announced = {};
            }
        }
        // Frames not announced yet may still be drawing: they end once the producer is idle.
        uint64 frame = 0;
        while (isProducerIdle == true && mNoticeCount < MAX_WORLD_FRAME_NOTICES && takeUnannounced(frame) == true)
        {
            if (frame != 0)
            {
                push(WorldFrameNoticeKind::Discarded, frame);
            }
        }
    }
    finishLocal(isProducerIdle);
}

bool HostedFrameTracker::TakeNotice(WorldFrameNotice& outNotice) noexcept
{
    if (mNoticeCount == 0)
    {
        return false;
    }
    outNotice = mNotices[mNoticeFirst];
    mNoticeFirst = (mNoticeFirst + 1) % MAX_WORLD_FRAME_NOTICES;
    --mNoticeCount;
    return true;
}

bool HostedFrameTracker::HasFailed() const noexcept
{
    return mHasFailed;
}

bool HostedFrameTracker::IsChannelLost() const noexcept
{
    return mIsChannelLost;
}

bool HostedFrameTracker::IsIdle() const noexcept
{
    bool hasWorldFrame = mLocalCount != 0 || mNoticeCount != 0;
    for (usize i = 0; i < mUnannouncedCount; ++i)
    {
        hasWorldFrame = hasWorldFrame || mUnannounced[(mUnannouncedFirst + i) % MAX_TRACKED_SUBMISSIONS] != 0;
    }
    for (const AnnouncedFrame& announced : mAnnounced)
    {
        hasWorldFrame = hasWorldFrame || announced.Frame != 0;
    }
    return hasWorldFrame == false;
}

void HostedFrameTracker::push(WorldFrameNoticeKind kind, uint64 frame) noexcept
{
    // Callers check for room; a full queue means notices arrive faster than the presenter drains them.
    if (mNoticeCount == MAX_WORLD_FRAME_NOTICES)
    {
        mHasFailed = true;
        return;
    }
    mNotices[(mNoticeFirst + mNoticeCount) % MAX_WORLD_FRAME_NOTICES] = { .Kind = kind, .Frame = frame };
    ++mNoticeCount;
}

bool HostedFrameTracker::takeUnannounced(uint64& outFrame) noexcept
{
    if (mUnannouncedCount == 0)
    {
        return false;
    }
    outFrame = mUnannounced[mUnannouncedFirst];
    mUnannouncedFirst = (mUnannouncedFirst + 1) % MAX_TRACKED_SUBMISSIONS;
    --mUnannouncedCount;
    return true;
}

HostedFrameTracker::AnnouncedFrame* HostedFrameTracker::findAnnouncedOrNull(uint64 sequence) noexcept
{
    for (AnnouncedFrame& announced : mAnnounced)
    {
        if (announced.Frame != 0 && announced.Sequence == sequence)
        {
            return &announced;
        }
    }
    return nullptr;
}

void HostedFrameTracker::apply(const platform::HostedFrameNotice& notice) noexcept
{
    switch (notice.Kind)
    {
        case platform::HostedFrameNoticeKind::Announced:
        case platform::HostedFrameNoticeKind::Discarded: {
            uint64 frame = 0;
            // Announced and Discarded follow submission order, so each ends the oldest submission.
            if (takeUnannounced(frame) == false)
            {
                mHasFailed = true;
                return;
            }
            if (frame == 0)
            {
                return;
            }
            if (notice.Kind == platform::HostedFrameNoticeKind::Discarded)
            {
                push(WorldFrameNoticeKind::Discarded, frame);
                return;
            }
            AnnouncedFrame* freeOrNull = nullptr;
            for (usize i = 0; freeOrNull == nullptr && i < mAnnounced.GetSize(); ++i)
            {
                freeOrNull = mAnnounced[i].Frame == 0 ? &mAnnounced[i] : nullptr;
            }
            if (freeOrNull == nullptr)
            {
                mHasFailed = true;
                return;
            }
            *freeOrNull = { .Frame = frame, .Sequence = notice.Sequence };
            push(WorldFrameNoticeKind::ProducerComplete, frame);
            return;
        }
        case platform::HostedFrameNoticeKind::Presented: {
            const AnnouncedFrame* announcedOrNull = findAnnouncedOrNull(notice.Sequence);
            if (announcedOrNull != nullptr)
            {
                push(WorldFrameNoticeKind::Presented, announcedOrNull->Frame);
            }
            return;
        }
        case platform::HostedFrameNoticeKind::Released: {
            AnnouncedFrame* announcedOrNull = findAnnouncedOrNull(notice.Sequence);
            if (announcedOrNull != nullptr)
            {
                push(WorldFrameNoticeKind::Returned, announcedOrNull->Frame);
                *announcedOrNull = {};
            }
            return;
        }
    }
}

void HostedFrameTracker::finishLocal(bool isProducerIdle) noexcept
{
    // Completion is in submission order, so an idle producer finished every local frame.
    if (isProducerIdle == false || mLocalCount == 0)
    {
        return;
    }
    usize finished = 0;
    while (finished < mLocalCount && mNoticeCount + 2 <= MAX_WORLD_FRAME_NOTICES)
    {
        if (mIsLocalShown[finished] == true)
        {
            push(WorldFrameNoticeKind::ProducerComplete, mLocal[finished]);
            push(WorldFrameNoticeKind::Returned, mLocal[finished]);
        }
        else
        {
            push(WorldFrameNoticeKind::Discarded, mLocal[finished]);
        }
        ++finished;
    }
    for (usize i = finished; i < mLocalCount; ++i)
    {
        mLocal[i - finished] = mLocal[i];
        mIsLocalShown[i - finished] = mIsLocalShown[i];
    }
    mLocalCount -= finished;
}
} // namespace ludus::runtime::game_host
