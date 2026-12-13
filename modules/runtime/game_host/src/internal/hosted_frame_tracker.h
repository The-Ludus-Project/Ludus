#pragma once

// Follows each World frame FramePresenter submits until its producer and consumer are done with it
// (ADR 0028, "Editor hosted consumer" and "FramePresenter slot reclamation"). A hosted window's
// channel reports which frames it announced or discarded, in submission order, and which images
// the Editor's compositor showed and returned. A window the presenter shows itself presents each
// frame at its own submission and returns it when the GPU work completes.

#include <ludus/foundation/base/types.h>

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/platform/hosted_surface.h>

namespace ludus::runtime::game_host
{
/// What happened to one submitted World frame. Frames are the presenter's nonzero World frame numbers.
enum class WorldFrameNoticeKind : foundation::uint8
{
    /// The frame's GPU work completed.
    ProducerComplete = 1,
    /// A compositor submission sampled the frame's image: it became the presented frame.
    Presented = 2,
    /// The consumer finished its last use of the image. Without an earlier Presented it was never shown.
    Returned = 3,
    /// The GPU work completed and the frame will never be shown: both producer and consumer are done.
    Discarded = 4,
};

/// One notice for one submitted World frame.
struct WorldFrameNotice final
{
    WorldFrameNoticeKind Kind = WorldFrameNoticeKind::ProducerComplete;
    foundation::uint64 Frame = 0;
};

/// Hosted submissions that can await their announcement: every image of the RHI producer's
/// generations, with room to spare.
inline constexpr foundation::usize MAX_TRACKED_SUBMISSIONS = 16;
/// World notices waiting for WorldPresentation. One channel notice yields at most one.
inline constexpr foundation::usize MAX_WORLD_FRAME_NOTICES = 32;

/// Loop-thread only; owned by FramePresenter.
class HostedFrameTracker final
{
public:
    /// @brief Begin tracking the frames of one window.
    /// @param channelOrNull The hosted window's surface channel, or null for a window the presenter shows itself.
    /// @return false when the channel cannot keep frame notices; nothing is tracked then.
    [[nodiscard]] bool Start(platform::HostedSurfaceChannel* channelOrNull) noexcept;
    /// Forget every frame; the device that drew them is gone.
    void Reset() noexcept;

    /// @brief Record one submitted frame, in submission order.
    /// @param frame The presenter's World frame number, or zero for a frame no snapshot owns (the clear path).
    /// @param isHostedSubmission Whether the device handed the frame to the hosted surface. Ignored without a channel.
    /// @return false when more submissions await announcement than MAX_TRACKED_SUBMISSIONS; tracking has failed then.
    [[nodiscard]] bool RecordSubmission(foundation::uint64 frame, bool isHostedSubmission) noexcept;
    /// @brief Collect what the channel reported.
    /// @param isProducerIdle Whether every submitted frame's GPU work has completed.
    void Poll(bool isProducerIdle) noexcept;
    /// Take the oldest World notice. Returns false when none waits.
    [[nodiscard]] bool TakeNotice(WorldFrameNotice& outNotice) noexcept;

    /// Whether frame tracking was lost: the channel overflowed its notices or more frames waited than fit.
    [[nodiscard]] bool HasFailed() const noexcept;
    /// Whether the hosted channel is gone; its consumer then holds no image.
    [[nodiscard]] bool IsChannelLost() const noexcept;
    /// Whether no submitted World frame still waits for a notice.
    [[nodiscard]] bool IsIdle() const noexcept;

private:
    struct AnnouncedFrame final
    {
        foundation::uint64 Frame = 0;
        foundation::uint64 Sequence = 0;
    };

    void push(WorldFrameNoticeKind kind, foundation::uint64 frame) noexcept;
    [[nodiscard]] bool takeUnannounced(foundation::uint64& outFrame) noexcept;
    [[nodiscard]] AnnouncedFrame* findAnnouncedOrNull(foundation::uint64 sequence) noexcept;
    void apply(const platform::HostedFrameNotice& notice) noexcept;
    void finishLocal(bool isProducerIdle) noexcept;

    platform::HostedSurfaceChannel* mChannelOrNull = nullptr;
    // Hosted submissions awaiting Announced or Discarded, oldest first; zero for a frame no snapshot owns.
    foundation::StaticArray<foundation::uint64, MAX_TRACKED_SUBMISSIONS> mUnannounced{};
    foundation::usize mUnannouncedFirst = 0;
    foundation::usize mUnannouncedCount = 0;
    // Announced World frames awaiting their Release.
    foundation::StaticArray<AnnouncedFrame, MAX_TRACKED_SUBMISSIONS> mAnnounced{};
    // Frames the presenter showed itself, or that never reached the hosted surface, awaiting GPU completion.
    foundation::StaticArray<foundation::uint64, MAX_TRACKED_SUBMISSIONS> mLocal{};
    foundation::StaticArray<bool, MAX_TRACKED_SUBMISSIONS> mIsLocalShown{};
    foundation::usize mLocalCount = 0;
    // NOLINTNEXTLINE(bugprone-invalid-enum-default-initialization): each element keeps its member initializers.
    foundation::StaticArray<WorldFrameNotice, MAX_WORLD_FRAME_NOTICES> mNotices{};
    foundation::usize mNoticeFirst = 0;
    foundation::usize mNoticeCount = 0;
    bool mIsHosted = false;
    bool mIsChannelLost = false;
    bool mHasFailed = false;
};
} // namespace ludus::runtime::game_host
