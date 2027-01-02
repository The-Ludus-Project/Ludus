#include <ludus/gameplay/camera/tracked_shot.hpp>

#include <ludus/foundation/math/dynamics.hpp>
#include <ludus/foundation/math/precision.hpp>
#include <ludus/foundation/math/quaternion.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>

namespace ludus::gameplay::camera
{
namespace math = foundation::math;
using foundation::float32;
using foundation::float64;
using foundation::uint32;
using foundation::uint64;

namespace
{
constexpr float64 MICROSECONDS_PER_SECOND = 1.0e6;
/// Farthest tracked travel from one mapping origin, in world units. Keeps narrowed displacements finite.
constexpr float64 MAX_TRACKED_TRAVEL = 1.0e7;
/// Horizontal length of the unit forward axis below which pan and roll are not separable: about 0.6 degrees
/// from straight up or down.
constexpr float32 MIN_HORIZONTAL_FORWARD = 0.01F;
/// Sweeps of one move: the direct path, a slide along the first blocker and one along the second.
constexpr uint32 MAX_COLLISION_SWEEPS = 3;
/// Bounds how far a grazing contact backs off to keep CAMERA_COLLISION_SKIN along the contact normal.
constexpr float64 MIN_APPROACH_COSINE = 0.1;

/// Pan about up, then tilt about right, then roll about the lens axis, in radians.
struct ViewAngles final
{
    float32 Pan = 0;
    float32 Tilt = 0;
    float32 Roll = 0;
};

math::Vector3d Widen(math::Vector3 value) noexcept
{
    return {static_cast<float64>(value.X), static_cast<float64>(value.Y), static_cast<float64>(value.Z)};
}

math::Quaternion MakePanTilt(float32 pan, float32 tilt) noexcept
{
    return math::FromRotationVector({0, pan, 0}) * math::FromRotationVector({tilt, 0, 0});
}

/// False near the poles, where pan and roll turn about the same axis.
bool TryGetViewAngles(math::Quaternion orientation, ViewAngles& outAngles) noexcept
{
    const math::Vector3 forward = math::Rotate(orientation, {0, 0, -1});
    const float32 horizontal = math::Length(math::Vector2{forward.X, forward.Z});
    if (horizontal < MIN_HORIZONTAL_FORWARD)
    {
        return false;
    }
    const float32 pan = math::Atan2(-forward.X, -forward.Z);
    const float32 tilt = math::Atan2(forward.Y, horizontal);
    outAngles =
    {
        .Pan = pan,
        .Tilt = tilt,
        .Roll = math::ToRotationVector(math::Conjugate(MakePanTilt(pan, tilt)) * orientation).Z,
    };
    return true;
}

bool HasTravelLock(const ShotLocks& locks) noexcept
{
    return locks.IsRightLocked == true || locks.IsUpLocked == true || locks.IsForwardLocked == true;
}

bool HasTurnLock(const ShotLocks& locks) noexcept
{
    return locks.IsPanLocked == true || locks.IsTiltLocked == true || locks.IsRollLocked == true;
}

bool IsValidPose(const CameraPose& pose) noexcept
{
    return ValidateCameraSample({ .Pose = pose }) == CameraStatus::Success;
}
} // namespace

CameraStatus TrackedShot::Start(const CameraSample& tracked, uint64 timeUs) noexcept
{
    if (ValidateCameraSample(tracked) != CameraStatus::Success)
    {
        return CameraStatus::InvalidInput;
    }
    const uint64 nextRevision = mHasStarted == true ? mShot.DiscontinuityRevision + 1 : 0;
    mShot = tracked;
    mShot.DiscontinuityRevision = math::Max(tracked.DiscontinuityRevision, nextRevision);
    mStartingView = tracked.Pose.Orientation;
    settle(tracked.Pose);
    mTimeUs = timeUs;
    mContact = ShotContact::Clear;
    mHasStarted = true;
    mIsClutched = false;
    mIsLost = false;
    return CameraStatus::Success;
}

void TrackedShot::settle(const CameraPose& tracked) noexcept
{
    mTracked = tracked;
    mTarget = mShot.Pose;
    mTrail = {};
    mShouldSettle = false;
    rebase();
}

void TrackedShot::rebase() noexcept
{
    // Collision can hold the shot away from its stabilized target. Move the target by that offset so leaving a wall
    // does not first have to undo the blocked travel. Without a blocker the offset is exactly zero.
    mTarget.Position = mTarget.Position + (mShot.Pose.Position - (mTarget.Position - mTrail));
    mAnchor = mTarget;
    mTrackedOrigin = mTracked;
    mTrackedToShot = {};
    if (mAnchor.Orientation != mTrackedOrigin.Orientation)
    {
        const math::Quaternion turn = mAnchor.Orientation * math::Conjugate(mTrackedOrigin.Orientation);
        const math::MathStatus status = math::TryNormalize(turn, mTrackedToShot);
        LUDUS_ASSERT(status == math::MathStatus::Success);
        static_cast<void>(status);
    }
}

CameraStatus TrackedShot::SetMotion(const ShotMotion& motion) noexcept
{
    if (math::IsFinite(motion.Scale) == false || motion.Scale < MIN_SHOT_MOTION_SCALE ||
        motion.Scale > MAX_SHOT_MOTION_SCALE || math::IsFinite(motion.StabilizationHalfLifeSeconds) == false ||
        motion.StabilizationHalfLifeSeconds < 0 ||
        motion.StabilizationHalfLifeSeconds > MAX_SHOT_STABILIZATION_HALF_LIFE_SECONDS)
    {
        return CameraStatus::InvalidInput;
    }
    // A held shot settles when it continues, so only a live one needs a new mapping now.
    if (mHasStarted == true && mIsClutched == false && mIsLost == false && mShouldSettle == false)
    {
        if (motion.StabilizationHalfLifeSeconds == 0)
        {
            // Raw motion has no trail. Adopt the published framing so dropping it does not jump.
            settle(mTracked);
        }
        else
        {
            rebase();
        }
    }
    mMotion = motion;
    return CameraStatus::Success;
}

CameraStatus TrackedShot::SetLens(const PhysicalCameraSettings& settings,
                                  float32 viewportAspect,
                                  PhysicalCameraDiagnostic& outDiagnostic) noexcept
{
    outDiagnostic = {};
    if (mHasStarted == false)
    {
        outDiagnostic.Status = CameraStatus::StaleHandle;
        return CameraStatus::StaleHandle;
    }
    PhysicalCameraResolution resolution;
    const CameraStatus status =
        TryResolvePhysicalCamera(settings, mShot.Lens, { .ViewportAspect = viewportAspect }, resolution, outDiagnostic);
    if (status == CameraStatus::Success)
    {
        mShot.Lens = resolution.Lens;
        mShot.Optics = resolution.Optics;
    }
    return status;
}

void TrackedShot::HoldClutch() noexcept
{
    mIsClutched = mHasStarted;
}

CameraStatus TrackedShot::ReleaseClutch() noexcept
{
    if (mHasStarted == false)
    {
        return CameraStatus::StaleHandle;
    }
    if (mIsClutched == false)
    {
        return CameraStatus::Success;
    }
    if (mIsLost == true)
    {
        return CameraStatus::NoValidPose;
    }
    mIsClutched = false;
    mShouldSettle = true;
    return CameraStatus::Success;
}

CameraStatus TrackedShot::Recenter() noexcept
{
    if (mHasStarted == false)
    {
        return CameraStatus::StaleHandle;
    }
    if (mIsClutched == false && mIsLost == false && mShouldSettle == false)
    {
        rebase();
    }
    mStartingView = mShot.Pose.Orientation;
    return CameraStatus::Success;
}

CameraStatus TrackedShot::Teleport(const CameraPose& poseWorld) noexcept
{
    if (mHasStarted == false)
    {
        return CameraStatus::StaleHandle;
    }
    if (IsValidPose(poseWorld) == false)
    {
        return CameraStatus::InvalidInput;
    }
    mShot.Pose = poseWorld;
    ++mShot.DiscontinuityRevision;
    mStartingView = poseWorld.Orientation;
    mContact = ShotContact::Clear;
    mShouldSettle = true;
    return CameraStatus::Success;
}

void TrackedShot::LoseTracking() noexcept
{
    mIsLost = mHasStarted;
}

CameraStatus TrackedShot::Resume() noexcept
{
    if (mHasStarted == false)
    {
        return CameraStatus::StaleHandle;
    }
    if (mIsLost == true)
    {
        mIsLost = false;
        mShouldSettle = true;
    }
    return CameraStatus::Success;
}

math::Quaternion TrackedShot::applyRotationLocks(math::Quaternion orientation) const noexcept
{
    const ShotLocks& locks = mMotion.Locks;
    if (HasTurnLock(locks) == false)
    {
        return orientation;
    }
    if (locks.IsPanLocked == true && locks.IsTiltLocked == true && locks.IsRollLocked == true)
    {
        return mAnchor.Orientation;
    }
    const math::Quaternion worldToStart = math::Conjugate(mStartingView);
    ViewAngles angles;
    ViewAngles locked;
    if (TryGetViewAngles(worldToStart * orientation, angles) == false ||
        TryGetViewAngles(worldToStart * mAnchor.Orientation, locked) == false)
    {
        return mTarget.Orientation;
    }
    return mStartingView *
           MakePanTilt(locks.IsPanLocked == true ? locked.Pan : angles.Pan,
                       locks.IsTiltLocked == true ? locked.Tilt : angles.Tilt) *
           math::FromRotationVector({0, 0, locks.IsRollLocked == true ? locked.Roll : angles.Roll});
}

CameraStatus TrackedShot::resolveTarget(const CameraPose& tracked, CameraPose& outTarget) const noexcept
{
    if (tracked == mTrackedOrigin)
    {
        outTarget = mAnchor;
        return CameraStatus::Success;
    }
    const ShotLocks& locks = mMotion.Locks;
    math::Vector3 travelTracked;
    if (math::TryMakeRelative(tracked.Position, mTrackedOrigin.Position, MAX_TRACKED_TRAVEL, travelTracked) !=
        math::MathStatus::Success)
    {
        return CameraStatus::OutOfRange;
    }
    // The identity mapping keeps full precision far from the World origin.
    math::Vector3d travelWorld = tracked.Position - mTrackedOrigin.Position;
    if (HasTravelLock(locks) == true)
    {
        math::Vector3 travelStart =
            math::Rotate(math::Conjugate(mStartingView), math::Rotate(mTrackedToShot, travelTracked));
        travelStart.X = locks.IsRightLocked == true ? 0 : travelStart.X;
        travelStart.Y = locks.IsUpLocked == true ? 0 : travelStart.Y;
        travelStart.Z = locks.IsForwardLocked == true ? 0 : travelStart.Z;
        travelWorld = Widen(math::Rotate(mStartingView, travelStart));
    }
    else if (mTrackedToShot != math::QuaternionIdentity())
    {
        travelWorld = Widen(math::Rotate(mTrackedToShot, travelTracked));
    }
    CameraPose target{ .Position = mAnchor.Position + travelWorld * mMotion.Scale };
    if (math::TryNormalize(applyRotationLocks(mTrackedToShot * tracked.Orientation), target.Orientation) !=
            math::MathStatus::Success ||
        IsValidPose(target) == false)
    {
        return CameraStatus::OutOfRange;
    }
    outTarget = target;
    return CameraStatus::Success;
}

CameraStatus TrackedShot::constrain(math::Vector3d requested,
                                    const ShotPresentation& presentation,
                                    math::Vector3d& outPosition,
                                    ShotContact& outContact) const noexcept
{
    if (mMotion.IsCollisionEnabled == false)
    {
        outPosition = requested;
        outContact = ShotContact::Clear;
        return CameraStatus::Success;
    }
    float64 radius = 0;
    if (presentation.CollisionOrNull == nullptr)
    {
        return CameraStatus::QueryUnavailable;
    }
    const CameraStatus status = TryComputeCameraGuardRadius(mShot.Lens, presentation.ViewportAspect, {}, radius);
    if (status != CameraStatus::Success)
    {
        return status;
    }
    math::Vector3d position = mShot.Pose.Position;
    const math::Vector3d requestedTravel = requested - position;
    math::Vector3d remaining = requestedTravel;
    ShotContact contact = ShotContact::Clear;
    for (uint32 i = 0; i < MAX_COLLISION_SWEEPS; ++i)
    {
        CameraSweepResult sweep;
        if (presentation.CollisionOrNull->TrySweepSphere({position, remaining, radius}, sweep) !=
            CameraQueryStatus::Success)
        {
            return CameraStatus::QueryUnavailable;
        }
        if (sweep.Outcome == CameraSweepOutcome::Clear)
        {
            position = i == 0 ? requested : position + remaining;
            break;
        }
        if (sweep.Outcome == CameraSweepOutcome::StartedOverlapping)
        {
            contact = i == 0 ? ShotContact::StartedInside : ShotContact::Blocked;
            break;
        }
        contact = ShotContact::Blocked;
        const float64 length = math::Length(remaining);
        if (length == 0)
        {
            break;
        }
        const math::Vector3d direction = remaining * (1.0 / length);
        const float64 approach = sweep.HasNormal == true ? -math::Dot(direction, sweep.NormalWorld) : 1.0;
        const float64 step =
            math::Max(0.0, length * sweep.Fraction - CAMERA_COLLISION_SKIN / math::Max(approach, MIN_APPROACH_COSINE));
        position = position + direction * step;
        if (sweep.HasNormal == false)
        {
            break;
        }
        remaining = direction * (length - step);
        remaining = remaining - sweep.NormalWorld * math::Min(math::Dot(remaining, sweep.NormalWorld), 0.0);
        // A slide that turns back comes from a corner: stop there instead of oscillating between its walls.
        if (math::Dot(remaining, requestedTravel) <= 0)
        {
            break;
        }
    }
    outPosition = position;
    outContact = contact;
    return CameraStatus::Success;
}

CameraStatus
TrackedShot::Evaluate(const CameraSample& tracked, const ShotPresentation& presentation, CameraSample& outShot) noexcept
{
    if (mHasStarted == false)
    {
        return CameraStatus::StaleHandle;
    }
    if (presentation.TimeUs < mTimeUs || ValidateCameraSample(tracked) != CameraStatus::Success)
    {
        return CameraStatus::InvalidInput;
    }
    if (mIsLost == true)
    {
        return CameraStatus::NoValidPose;
    }
    CameraSample shot = mShot;
    shot.PreviousTick = tracked.PreviousTick;
    shot.CurrentTick = tracked.CurrentTick;
    shot.RenderAlpha = tracked.RenderAlpha;
    ++shot.PresentationSequence;
    if (mIsClutched == true)
    {
        mTracked = tracked.Pose;
        mTimeUs = presentation.TimeUs;
        mShot = shot;
        outShot = shot;
        return CameraStatus::Success;
    }
    if (mShouldSettle == true)
    {
        settle(tracked.Pose);
    }
    CameraPose target;
    CameraStatus status = resolveTarget(tracked.Pose, target);
    if (status != CameraStatus::Success)
    {
        return status;
    }

    // A first-order filter integrated exactly for a target that moved in a straight line since the last frame. The
    // trail after a steady move then depends on elapsed time, not on how many frames were drawn. Keeping the trail
    // rather than the filtered pose makes the history independent of the World origin and of a rebase.
    math::Vector3d trail;
    math::Vector3 trailRotation;
    const float64 halfLife = static_cast<float64>(mMotion.StabilizationHalfLifeSeconds);
    if (halfLife != 0)
    {
        const float64 elapsed = static_cast<float64>(presentation.TimeUs - mTimeUs) / MICROSECONDS_PER_SECOND;
        math::LinearDragStep step;
        if (math::TryComputeLinearDragStep(math::Log(2.0) / halfLife, elapsed, step) != math::MathStatus::Success)
        {
            return CameraStatus::OutOfRange;
        }
        const float64 retained = step.VelocityScale;
        const float64 followed = elapsed == 0 ? 1.0 : step.DistanceScale / elapsed;
        trail = mTrail * retained + (target.Position - mTarget.Position) * followed;
        const math::Vector3 turn = math::ToRotationVector(math::Conjugate(mTarget.Orientation) * target.Orientation);
        const math::Vector3 error =
            math::ToRotationVector(math::Conjugate(mShot.Pose.Orientation) * target.Orientation);
        trailRotation = (error - turn) * static_cast<float32>(retained) + turn * static_cast<float32>(followed);
    }
    shot.Pose = target;
    if (trailRotation != math::Vector3{} &&
        math::TryNormalize(target.Orientation * math::FromRotationVector(-trailRotation), shot.Pose.Orientation) !=
            math::MathStatus::Success)
    {
        return CameraStatus::OutOfRange;
    }
    ShotContact contact = ShotContact::Clear;
    status = constrain(target.Position - trail, presentation, shot.Pose.Position, contact);
    if (status != CameraStatus::Success)
    {
        return status;
    }
    if (ValidateCameraSample(shot) != CameraStatus::Success)
    {
        return CameraStatus::OutOfRange;
    }
    mTracked = tracked.Pose;
    mTarget = target;
    mTrail = trail;
    mTimeUs = presentation.TimeUs;
    mContact = contact;
    mShot = shot;
    outShot = shot;
    return CameraStatus::Success;
}
} // namespace ludus::gameplay::camera
