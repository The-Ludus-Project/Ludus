#pragma once

/// @file
/// @brief Operator controls over one tracked shot: motion scale, clutch, recenter, teleport, axis locks,
/// stabilization, optional collision and the physical lens.
///
/// TrackedCamera turns device samples into a handheld World pose. TrackedShot sits between that pose and the view:
/// it decides how far the shot travels for each step the operator takes. See "Work a large World from a small room"
/// in docs/architecture/virtual-camera.md.

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/math/quaternion.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/gameplay/camera/camera.hpp>
#include <ludus/gameplay/camera/collision.hpp>
#include <ludus/gameplay/camera/physical_camera.hpp>

namespace ludus::gameplay::camera
{
/// Smallest admitted multiplier of tracked displacement.
inline constexpr foundation::float64 MIN_SHOT_MOTION_SCALE = 0.01;
/// Largest admitted multiplier of tracked displacement.
inline constexpr foundation::float64 MAX_SHOT_MOTION_SCALE = 1000.0;
/// Longest admitted stabilization half-life, in seconds.
inline constexpr foundation::float32 MAX_SHOT_STABILIZATION_HALF_LIFE_SECONDS = 1.0F;

/// Degrees of freedom the shot ignores, in the axes of the starting view.
///
/// The starting view is the last Start, Recenter or Teleport. Motion scale changes and clutching keep it, so a dolly
/// stays on the same line for a whole move. A locked axis keeps the value it had when it was locked.
struct ShotLocks final
{
    /// Ignore travel along the starting view's right axis.
    bool IsRightLocked = false;
    /// Ignore travel along the starting view's up axis.
    bool IsUpLocked = false;
    /// Ignore travel along the starting view's forward axis.
    bool IsForwardLocked = false;
    /// Ignore turning left and right.
    bool IsPanLocked = false;
    /// Ignore tilting up and down.
    bool IsTiltLocked = false;
    /// Ignore rolling about the lens axis, which keeps the starting horizon.
    bool IsRollLocked = false;
    /// Exact memberwise comparison.
    [[nodiscard]] friend constexpr bool operator==(const ShotLocks&, const ShotLocks&) = default;
};

/// How tracked motion becomes shot motion. The default passes tracked motion through unchanged.
struct ShotMotion final
{
    /// World displacement per unit of tracked displacement, in MIN_SHOT_MOTION_SCALE..MAX_SHOT_MOTION_SCALE.
    /// Rotation is never scaled.
    foundation::float64 Scale = 1.0;
    /// Ignored degrees of freedom.
    ShotLocks Locks{};
    /// Seconds after which half of a held error remains, in 0..MAX_SHOT_STABILIZATION_HALF_LIFE_SECONDS. Zero is the
    /// raw handheld motion. A steady move trails the operator by half-life / ln(2) seconds.
    foundation::float32 StabilizationHalfLifeSeconds = 0.0F;
    /// Whether the shot stops at blockers. Evaluate then needs collision queries.
    bool IsCollisionEnabled = false;
    /// Exact memberwise comparison.
    [[nodiscard]] friend constexpr bool operator==(const ShotMotion&, const ShotMotion&) = default;
};

/// What the last evaluated move met.
enum class ShotContact : foundation::uint8
{
    /// The shot reached its requested position, or collision is off.
    Clear,
    /// A blocker shortened the move. The shot stopped at it or slid along it.
    Blocked,
    /// The camera already overlapped a blocker, so it can turn but not travel. Teleport or turn collision off.
    StartedInside,
};

/// Inputs of one evaluation that belong to the presentation, not the operator.
struct ShotPresentation final
{
    /// Nondecreasing presentation time in microseconds, on the clock that evaluated the tracked pose.
    foundation::uint64 TimeUs = 0;
    /// Width / height of the widest drawable showing the shot. Read only when collision is enabled.
    foundation::float32 ViewportAspect = DEFAULT_CAMERA_VIEWPORT_ASPECT;
    /// Queries borrowed for this call; null when the host has no collision scene.
    const CameraCollisionQueries* CollisionOrNull = nullptr;
};

/// @brief Single-owner presentation state between a tracked handheld pose and the published shot.
///
/// Every change of scale, lock, stabilization or clutch continues from the published framing. Only Start and Teleport
/// cut, and only they advance CameraSample::DiscontinuityRevision, which tells renderers to drop view history.
/// Absolute mapping is deliberate: while the controls are unchanged, returning the device to a mark returns the shot.
/// No allocation and no borrowed state between calls. Use one instance per output.
class TrackedShot final
{
public:
    /// Begin at a tracked pose with its lens and optics, keeping the operator's motion settings. This is a cut.
    /// @param tracked Valid sample from TrackedCamera::Present or TrackedCamera::GetView.
    /// @param timeUs Presentation time of the sample in microseconds.
    /// @return InvalidInput for an invalid sample; the previous shot is then intact.
    [[nodiscard]] CameraStatus Start(const CameraSample& tracked, foundation::uint64 timeUs) noexcept;

    /// @brief Publish the shot for one frame.
    ///
    /// Applies scale and locks, then stabilization, then collision. While the clutch is held it observes the tracked
    /// pose and publishes the held framing.
    /// @param tracked Current tracked sample; only its pose and tick metadata are read.
    /// @param presentation Time, aspect and optional collision queries.
    /// @param outShot Replaced only on Success.
    /// @return StaleHandle before Start, InvalidInput for an invalid sample or a time that runs backwards,
    /// NoValidPose after LoseTracking, OutOfRange when the move is not representable, and QueryUnavailable when
    /// collision is enabled but cannot answer. Every failure keeps the published shot.
    [[nodiscard]] CameraStatus
    Evaluate(const CameraSample& tracked, const ShotPresentation& presentation, CameraSample& outShot) noexcept;

    /// Replace the motion settings from the current framing. A moving shot keeps its stabilization history, so a scale
    /// change alters speed smoothly. InvalidInput keeps the previous settings.
    [[nodiscard]] CameraStatus SetMotion(const ShotMotion& motion) noexcept;

    /// @brief Resolve and apply a physical lens.
    /// @param settings Authored record. Its focal length, aperture, focus and exposure replace the shot's.
    /// @param viewportAspect Aspect of the drawable that shows the shot.
    /// @param outDiagnostic Replaced on every call; names the setting to change and its accepted range on failure.
    /// @return StaleHandle before Start, otherwise the status of TryResolvePhysicalCamera. Failure keeps the last
    /// accepted lens.
    [[nodiscard]] CameraStatus SetLens(const PhysicalCameraSettings& settings,
                                       foundation::float32 viewportAspect,
                                       PhysicalCameraDiagnostic& outDiagnostic) noexcept;

    /// Freeze the framing while the operator walks back. Idempotent; ignored before Start.
    void HoldClutch() noexcept;
    /// Continue from the held framing at the next evaluated pose. NoValidPose while tracking is lost keeps the clutch
    /// held, so a release can never jump to a stale pose.
    [[nodiscard]] CameraStatus ReleaseClutch() noexcept;

    /// Make the published framing the starting view that locks are measured from. The framing does not change.
    /// StaleHandle before Start.
    [[nodiscard]] CameraStatus Recenter() noexcept;
    /// Cut to a World pose and make it the starting view. Works while clutched or lost. Collision does not test the
    /// destination. StaleHandle before Start; InvalidInput keeps the shot.
    [[nodiscard]] CameraStatus Teleport(const CameraPose& poseWorld) noexcept;

    /// Hold the framing after a loss of tracking quality. A held clutch stays held.
    void LoseTracking() noexcept;
    /// Accept tracking again and continue from the held framing at the next evaluated pose. StaleHandle before Start.
    [[nodiscard]] CameraStatus Resume() noexcept;

    /// Last published shot, copied by value. Valid after a successful Start.
    [[nodiscard]] LUDUS_INLINE CameraSample GetShot() const noexcept
    {
        return mShot;
    }
    /// Current motion settings.
    [[nodiscard]] LUDUS_INLINE const ShotMotion& GetMotion() const noexcept
    {
        return mMotion;
    }
    /// Result of the last evaluated move.
    [[nodiscard]] LUDUS_INLINE ShotContact GetContact() const noexcept
    {
        return mContact;
    }
    /// Whether the operator holds the clutch.
    [[nodiscard]] LUDUS_INLINE bool IsClutched() const noexcept
    {
        return mIsClutched;
    }
    /// Whether the shot is frozen until Resume.
    [[nodiscard]] LUDUS_INLINE bool IsLost() const noexcept
    {
        return mIsLost;
    }

private:
    /// Map the current tracked pose to the current target, plus any offset a blocker holds.
    void rebase() noexcept;
    /// Rebase a held shot: the target is the framing itself and nothing trails it.
    void settle(const CameraPose& tracked) noexcept;
    [[nodiscard]] CameraStatus resolveTarget(const CameraPose& tracked, CameraPose& outTarget) const noexcept;
    [[nodiscard]] foundation::math::Quaternion
    applyRotationLocks(foundation::math::Quaternion orientation) const noexcept;
    [[nodiscard]] CameraStatus constrain(foundation::math::Vector3d requested,
                                         const ShotPresentation& presentation,
                                         foundation::math::Vector3d& outPosition,
                                         ShotContact& outContact) const noexcept;

    ShotMotion mMotion{};
    CameraSample mShot{};
    /// Tracked pose that maps to mAnchor.
    CameraPose mTrackedOrigin{};
    /// Target at mTrackedOrigin. Locked axes keep this value.
    CameraPose mAnchor{};
    /// Axes the locks are measured in.
    foundation::math::Quaternion mStartingView{};
    foundation::math::Quaternion mTrackedToShot{};
    /// Most recent tracked pose and the target it produced, before stabilization.
    CameraPose mTracked{};
    CameraPose mTarget{};
    /// How far the stabilized position trails the target, before collision.
    foundation::math::Vector3d mTrail{};
    foundation::uint64 mTimeUs = 0;
    ShotContact mContact = ShotContact::Clear;
    bool mHasStarted = false;
    bool mIsClutched = false;
    bool mIsLost = false;
    bool mShouldSettle = false;
};
} // namespace ludus::gameplay::camera
