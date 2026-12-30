#pragma once

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/gameplay/camera/camera.hpp>

namespace ludus::gameplay::camera
{
/// Maximum unread tracking poses per camera. A full queue rejects the incoming pose.
inline constexpr foundation::usize TRACKING_CAPACITY = 16;
/// Maximum hold or interpolation distance from a past sample, in microseconds.
inline constexpr foundation::uint64 MAX_TRACKING_AGE_US = 100000;

/// One ordered stream. Change Generation on reconnect and Origin on tracking-space reset.
struct TrackingStream final
{
    /// Session camera identity, independent of the device and authored cameras.
    foundation::uint64 CameraId = 1;
    /// Nonzero session generation.
    foundation::uint64 Generation = 1;
    /// Nonzero tracking coordinate frame generation.
    foundation::uint64 Origin = 1;
    /// Exact identity comparison.
    [[nodiscard]] friend constexpr bool operator==(const TrackingStream&, const TrackingStream&) = default;
};

/// Value copied from a calibrated adapter. All times use the presentation owner's monotonic clock.
struct TrackingSample final
{
    /// Identity checked before any state change.
    TrackingStream Stream{};
    /// Strictly increasing sequence within a stream.
    foundation::uint64 Sequence = 0;
    /// Strictly increasing capture time in microseconds.
    foundation::uint64 CaptureUs = 0;
    /// Right-handed, +Y up, forward -Z, metres. Orientation maps device axes to tracking axes.
    CameraPose DeviceToTracking{};
};

/// Copied at session start. The owner retires the session when replacing the World.
struct TrackingBinding final
{
    /// Stable nonzero identity of the selected World.
    foundation::uint64 WorldId = 1;
    /// Logical output distinct from Start.OutputId.
    foundation::uint64 OutputId = 2;
    /// Desired shot at calibration, including resolved virtual lens and optics.
    CameraSample Start{};
    /// Physical lens relative to the tracker, in metres.
    CameraPose LensToDevice{};
    /// Finite positive scale applied only to relative displacement.
    foundation::float64 UnitsPerMetre = 1;
};

/// Select the World and the instant at which to resolve a shot.
struct TrackingPresentation final
{
    /// Current World identity. Must match the active binding.
    foundation::uint64 WorldId;
    /// Nondecreasing presentation time in the same clock as CaptureUs.
    foundation::uint64 TimeUs;
};

/// Single-owner presentation state. No allocation or borrowed inputs. Use one instance per output.
class TrackedCamera final
{
public:
    /// Calibrate the first pose to the starting shot. A successful reset discards queued input.
    /// Invalid poses, IDs, scale or lens leave the previous session intact.
    [[nodiscard]] CameraStatus Start(const TrackingBinding& binding, const TrackingSample& first) noexcept;
    /// Accept ordered poses for later presentation. Stale, full, malformed and foreign input
    /// leaves the queue intact. During loss only Resume can admit a new pose.
    [[nodiscard]] CameraStatus Submit(const TrackingSample& sample) noexcept;
    /// Resolve at nondecreasing presentation time in microseconds, after World interpolation.
    /// Interpolate bracketed samples or hold a fresh one. A stale pose freezes the last shot until
    /// Resume. Failure preserves outView. Pass the current World's identity to reject a stale binding.
    [[nodiscard]] CameraStatus Present(TrackingPresentation presentation, CameraSample& outView) noexcept;
    /// Freeze the last publication and discard pending samples after a loss of tracking quality.
    void LoseTracking() noexcept;
    /// Recenter on the held shot with a fresh sample from the same session and same or newer
    /// tracking origin. Sequence can restart on an origin change. Failure preserves state.
    [[nodiscard]] CameraStatus Resume(const TrackingSample& sample, foundation::uint64 nowUs) noexcept;
    /// Current held view, copied by value. Valid after a successful Start.
    [[nodiscard]] LUDUS_INLINE CameraSample GetView() const noexcept
    {
        return mView;
    }

private:
    TrackingBinding mBinding{};
    CameraSample mView{};
    CameraPose mAnchor{};
    CameraPose mCalibration{};
    TrackingSample mPast{};
    foundation::StaticArray<TrackingSample, TRACKING_CAPACITY> mPending{};
    foundation::usize mHead = 0;
    foundation::usize mCount = 0;
    foundation::uint64 mTimeUs = 0;
    bool mHasStarted = false;
    bool mIsLost = false;
};

/// Built-in looping dolly and pan, sampled directly at elapsed microseconds. Use time zero
/// for Start and increasing times for Submit. No device, asset or wall clock is required.
[[nodiscard]] TrackingSample MakeTrackingReplaySample(TrackingStream stream, foundation::uint64 elapsedUs) noexcept;
} // namespace ludus::gameplay::camera
