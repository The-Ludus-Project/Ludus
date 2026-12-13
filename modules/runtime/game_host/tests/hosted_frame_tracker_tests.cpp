// HostedFrameTracker: how a hosted window's frame notices, or a window the presenter shows itself,
// become the producer, presentation and consumer notices of each submitted World frame (ADR 0028).
// A scripted channel plays the hosted window; no GPU is needed.
#include "internal/hosted_frame_tracker.h"

#include <ludus/foundation/base/types.h>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/platform/hosted_surface.h>

#include <catch2/catch_test_macros.hpp>

namespace ludus::runtime::game_host::tests
{
namespace
{
using namespace foundation;
using platform::HostedFrameNotice;
using platform::HostedFrameNoticeKind;
using platform::HostedSurfaceStatus;

constexpr usize MAX_SCRIPTED_NOTICES = 32;

class ScriptedChannel final : public platform::HostedSurfaceChannel
{
public:
    HostedSurfaceStatus PublishImages(platform::HostedSurfaceImages&) noexcept override
    {
        return HostedSurfaceStatus::Unavailable;
    }
    HostedSurfaceStatus Present(uint32, uint32, uint64) noexcept override
    {
        return HostedSurfaceStatus::Unavailable;
    }
    HostedSurfaceStatus TakeRelease(platform::HostedImageRelease&) noexcept override
    {
        return HostedSurfaceStatus::Busy;
    }
    bool TryGetConsumerAdapter(platform::HostedAdapterIdentity&) const noexcept override
    {
        return false;
    }
    bool TrackFrames() noexcept override
    {
        IsTracking = true;
        return CanTrack;
    }
    HostedSurfaceStatus TakeFrameNotice(HostedFrameNotice& outNotice) noexcept override
    {
        if (mFirst < mCount)
        {
            outNotice = mNotices[mFirst];
            ++mFirst;
            return HostedSurfaceStatus::Ok;
        }
        return EndStatus;
    }

    void Push(HostedFrameNoticeKind kind, uint64 sequence)
    {
        REQUIRE(mCount < MAX_SCRIPTED_NOTICES);
        mNotices[mCount] =
        {
            .Kind = kind,
            .Generation = 1,
            .Image = static_cast<uint32>(sequence % 3),
            .Sequence = sequence,
        };
        ++mCount;
    }

    bool CanTrack = true;
    bool IsTracking = false;
    HostedSurfaceStatus EndStatus = HostedSurfaceStatus::Busy;

private:
    // NOLINTNEXTLINE(bugprone-invalid-enum-default-initialization): each element keeps its member initializers.
    StaticArray<HostedFrameNotice, MAX_SCRIPTED_NOTICES> mNotices{};
    usize mFirst = 0;
    usize mCount = 0;
};

struct Collected final
{
    // NOLINTNEXTLINE(bugprone-invalid-enum-default-initialization): each element keeps its member initializers.
    StaticArray<WorldFrameNotice, MAX_WORLD_FRAME_NOTICES> Notices{};
    usize Count = 0;
};

Collected Drain(HostedFrameTracker& inoutTracker)
{
    Collected collected;
    WorldFrameNotice notice;
    while (inoutTracker.TakeNotice(notice) == true)
    {
        REQUIRE(collected.Count < MAX_WORLD_FRAME_NOTICES);
        collected.Notices[collected.Count] = notice;
        ++collected.Count;
    }
    return collected;
}

void CheckNotice(const Collected& collected, usize index, WorldFrameNoticeKind kind, uint64 frame)
{
    REQUIRE(index < collected.Count);
    CHECK(collected.Notices[index].Kind == kind);
    CHECK(collected.Notices[index].Frame == frame);
}
} // namespace

TEST_CASE("A hosted frame is complete when announced, presented when shown and returned when released",
          "[game_host][world][hosted]")
{
    ScriptedChannel channel;
    HostedFrameTracker tracker;
    REQUIRE(tracker.Start(&channel));
    CHECK(channel.IsTracking);
    // A clear-path frame occupies a submission but names no World frame.
    REQUIRE(tracker.RecordSubmission(0, true));
    REQUIRE(tracker.RecordSubmission(1, true));
    REQUIRE(tracker.RecordSubmission(2, true));
    CHECK_FALSE(tracker.IsIdle());

    channel.Push(HostedFrameNoticeKind::Announced, 10);
    channel.Push(HostedFrameNoticeKind::Announced, 11);
    channel.Push(HostedFrameNoticeKind::Discarded, 12);
    // The compositor shows frame 1, and a duplicate report changes nothing.
    channel.Push(HostedFrameNoticeKind::Presented, 11);
    channel.Push(HostedFrameNoticeKind::Released, 10);
    channel.Push(HostedFrameNoticeKind::Released, 11);
    channel.Push(HostedFrameNoticeKind::Presented, 11);
    tracker.Poll(false);
    const Collected collected = Drain(tracker);
    REQUIRE(collected.Count == 4);
    CheckNotice(collected, 0, WorldFrameNoticeKind::ProducerComplete, 1);
    CheckNotice(collected, 1, WorldFrameNoticeKind::Discarded, 2);
    CheckNotice(collected, 2, WorldFrameNoticeKind::Presented, 1);
    CheckNotice(collected, 3, WorldFrameNoticeKind::Returned, 1);
    CHECK(tracker.IsIdle());
    CHECK_FALSE(tracker.HasFailed());
}

TEST_CASE("A frame the device never handed to the hosted surface ends unshown", "[game_host][world][hosted]")
{
    ScriptedChannel channel;
    HostedFrameTracker tracker;
    REQUIRE(tracker.Start(&channel));
    // The surface skipped acquisition: the device drew nothing it could announce.
    REQUIRE(tracker.RecordSubmission(1, false));
    tracker.Poll(false);
    CHECK(Drain(tracker).Count == 0);
    tracker.Poll(true);
    const Collected collected = Drain(tracker);
    REQUIRE(collected.Count == 1);
    CheckNotice(collected, 0, WorldFrameNoticeKind::Discarded, 1);
    CHECK(tracker.IsIdle());
}

TEST_CASE("A lost hosted channel returns announced frames and discards the rest once the producer is idle",
          "[game_host][world][hosted]")
{
    ScriptedChannel channel;
    HostedFrameTracker tracker;
    REQUIRE(tracker.Start(&channel));
    REQUIRE(tracker.RecordSubmission(1, true));
    REQUIRE(tracker.RecordSubmission(2, true));
    channel.Push(HostedFrameNoticeKind::Announced, 5);
    channel.EndStatus = HostedSurfaceStatus::Disconnected;
    tracker.Poll(false);
    CHECK(tracker.IsChannelLost());
    Collected collected = Drain(tracker);
    REQUIRE(collected.Count == 2);
    CheckNotice(collected, 0, WorldFrameNoticeKind::ProducerComplete, 1);
    CheckNotice(collected, 1, WorldFrameNoticeKind::Returned, 1);
    // Frame 2 may still be drawing: it ends only once the producer is idle.
    CHECK_FALSE(tracker.IsIdle());
    tracker.Poll(true);
    collected = Drain(tracker);
    REQUIRE(collected.Count == 1);
    CheckNotice(collected, 0, WorldFrameNoticeKind::Discarded, 2);
    // Later frames never reach the lost surface.
    REQUIRE(tracker.RecordSubmission(3, true));
    tracker.Poll(true);
    collected = Drain(tracker);
    REQUIRE(collected.Count == 1);
    CheckNotice(collected, 0, WorldFrameNoticeKind::Discarded, 3);
    CHECK(tracker.IsIdle());
}

TEST_CASE("Lost frame notices fail tracking", "[game_host][world][hosted]")
{
    SECTION("The channel cannot keep frame notices")
    {
        ScriptedChannel channel;
        channel.CanTrack = false;
        HostedFrameTracker tracker;
        CHECK_FALSE(tracker.Start(&channel));
    }
    SECTION("The channel's notice queue overflowed")
    {
        ScriptedChannel channel;
        HostedFrameTracker tracker;
        REQUIRE(tracker.Start(&channel));
        REQUIRE(tracker.RecordSubmission(1, true));
        channel.EndStatus = HostedSurfaceStatus::Unavailable;
        tracker.Poll(true);
        CHECK(tracker.HasFailed());
        // The frame still ends, so its slot is not leaked.
        const Collected collected = Drain(tracker);
        REQUIRE(collected.Count == 1);
        CheckNotice(collected, 0, WorldFrameNoticeKind::Discarded, 1);
    }
    SECTION("More frames wait for their announcement than fit")
    {
        ScriptedChannel channel;
        HostedFrameTracker tracker;
        REQUIRE(tracker.Start(&channel));
        for (usize i = 0; i < MAX_TRACKED_SUBMISSIONS; ++i)
        {
            REQUIRE(tracker.RecordSubmission(0, true));
        }
        CHECK_FALSE(tracker.RecordSubmission(1, true));
        CHECK(tracker.HasFailed());
    }
    SECTION("A notice announces more frames than were submitted")
    {
        ScriptedChannel channel;
        HostedFrameTracker tracker;
        REQUIRE(tracker.Start(&channel));
        channel.Push(HostedFrameNoticeKind::Announced, 1);
        tracker.Poll(false);
        CHECK(tracker.HasFailed());
    }
}

TEST_CASE("A window the presenter shows itself presents at submission and returns at completion",
          "[game_host][world][hosted]")
{
    HostedFrameTracker tracker;
    REQUIRE(tracker.Start(nullptr));
    REQUIRE(tracker.RecordSubmission(0, false));
    REQUIRE(tracker.RecordSubmission(1, true));
    Collected collected = Drain(tracker);
    REQUIRE(collected.Count == 1);
    CheckNotice(collected, 0, WorldFrameNoticeKind::Presented, 1);
    tracker.Poll(false);
    CHECK(Drain(tracker).Count == 0);
    CHECK_FALSE(tracker.IsIdle());
    tracker.Poll(true);
    collected = Drain(tracker);
    REQUIRE(collected.Count == 2);
    CheckNotice(collected, 0, WorldFrameNoticeKind::ProducerComplete, 1);
    CheckNotice(collected, 1, WorldFrameNoticeKind::Returned, 1);
    CHECK(tracker.IsIdle());
}
} // namespace ludus::runtime::game_host::tests
