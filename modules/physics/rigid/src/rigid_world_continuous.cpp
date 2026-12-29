// Selective continuous collision of a RigidWorld: conservative advancement of opted-in dynamic bodies along their
// integrated substep motion, linear and angular, against static colliders.
//
// Thanks to Brian Mirtich, "Impulse-based Dynamic Simulation of Rigid Body Systems", PhD thesis, University of
// California, Berkeley, 1996, chapter 2, for conservative advancement: a body may advance by the distance to its
// nearest obstacle divided by a bound on how fast any of its points approaches, and repeating that step reaches the
// time of impact from below without ever passing it. Ludus bounds the approach speed of a substep by
// |v| + |w| R, with R the largest distance from the center of mass to the body's solid colliders, follows the
// integrator's own motion substep by substep instead of an interpolation between the tick's end poses, and stops a
// body at the last time proven clear when the pass budget runs out. Thanks to Stephane Redon, Abderrahmane Kheddar
// and Sabine Coquillart, "Fast Continuous Collision Detection between Rigid Bodies", Computer Graphics Forum
// (Eurographics 2002) 21(3), sections 3-5, for requiring the earliest contact along the in-between motion across
// all candidates: every pass here measures every candidate at the same time, so the first contact wins whatever
// order the candidates are found in.

#include "internal/rigid_world_continuous.h"

#include "internal/rigid_math.h"
#include "internal/rigid_world_joints.h"
#include "internal/rigid_world_motion.h"

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/physics/collision/collision_world.h>
#include <ludus/physics/rigid/continuous.h>

namespace ludus::physics::rigid
{
namespace
{
namespace math = foundation::math;
using internal::Rotation;
using math::Vector3d;
using BodySlot = RigidWorldContinuous::BodySlot;

/// A sweep stops once a surface is within the target gap plus this fraction of it.
constexpr float64 HIT_TOLERANCE_FRACTION = 0.25;

/// A body turning further than this in one substep is swept against every triangle.
constexpr float64 MAX_PATH_TURN_RADIANS = 1.0;

static_assert(MAX_SUBSTEP_COUNT + 1 <= collision::MAX_SEPARATION_PATH_POSES);

/// A time along a sweep: a substep and the time into it.
struct SweepTime final
{
    uint32 Substep = 0;
    float64 Seconds = 0.0; ///< Time into the substep, in [0, substep duration].

    [[nodiscard]] bool IsStart() const noexcept
    {
        return Substep == 0 && Seconds == 0.0;
    }
};

/// Pose of a body's center of mass along its sweep.
struct CenterOfMassPose final
{
    Vector3d PositionWorld{};
    Rotation OrientationWorld{};
};

[[nodiscard]] collision::RigidPose ToBodyPose(const BodySlot& slot, const CenterOfMassPose& pose) noexcept
{
    const Rotation body = internal::Normalize(
        internal::Multiply(pose.OrientationWorld,
                           internal::Conjugate(RigidWorldMotion::ToRotation(slot.BodyFromCenterOfMass))));
    return
    {
        .PositionWorld = pose.PositionWorld - internal::Rotate(body, slot.CenterOfMassBody),
        .OrientationWorld = internal::Narrow(body),
    };
}

[[nodiscard]] collision::RigidPose ComposePose(const collision::RigidPose& body, const BodyLocalPose& local) noexcept
{
    const Rotation bodyRotation = internal::WidenNormalized(body.OrientationWorld);
    return
    {
        .PositionWorld = body.PositionWorld + internal::Rotate(bodyRotation, local.PositionBody),
        .OrientationWorld = internal::Narrow(
            internal::Normalize(internal::Multiply(bodyRotation, internal::WidenNormalized(local.OrientationBody)))),
    };
}
} // namespace

void RigidWorldContinuous::BeginTick(RigidWorld& inoutWorld) noexcept
{
    uint32 index = 0;
    for (BodySlot& slot : inoutWorld.mBodies)
    {
        if (slot.IsLive == true && slot.Continuous != ContinuousMode::Discrete)
        {
            slot.ContinuousIndex = index++;
        }
    }
    LUDUS_ASSERT(index <= inoutWorld.mSettings.MaxContinuousBodies);
}

void RigidWorldContinuous::RecordSegment(RigidWorld& inoutWorld, const BodySlot& slot, uint32 substep) noexcept
{
    inoutWorld
        .mSweepSegments[static_cast<usize>(slot.ContinuousIndex) * inoutWorld.mSettings.SubstepCount + substep] =
        {
            .StartCenterOfMassWorld = slot.CenterOfMassWorld,
            .StartOrientationWorld = slot.CenterOfMassOrientationWorld,
            .LinearVelocityWorld = slot.LinearVelocityWorld,
            .AngularVelocityWorld = slot.AngularVelocityWorld,
        };
}

class RigidWorldContinuous::BodySweep final
{
public:
    BodySweep(RigidWorld& inoutWorld, collision::CollisionReadView& inoutView, uint32 slotIndex) noexcept
        : mWorld(inoutWorld), mView(inoutView), mSlotIndex(slotIndex), mSlot(inoutWorld.mBodies[slotIndex]),
          mSubstepSeconds(inoutWorld.mSettings.TickSeconds / static_cast<float64>(inoutWorld.mSettings.SubstepCount)),
          mTarget(inoutWorld.mSettings.Continuous.TargetSeparationMeters),
          mHitThreshold(mTarget * (1.0 + HIT_TOLERANCE_FRACTION))
    {
    }

    /// Run the sweep, write its record and place the body. Returns false when a query failed.
    [[nodiscard]] bool Run(SweepState& outState, ContinuousDiagnostics& inoutDiagnostics) noexcept;

private:
    using SweepSegment = RigidWorld::SweepSegment;

    /// Nearest active obstacle of one pass.
    struct PassResult final
    {
        bool HasHit = false;
        float64 Separation = 0.0;
        collision::ColliderHandle MovingCollider{};
        collision::SeparationResult Closest{};
    };

    [[nodiscard]] const SweepSegment& getSegment(uint32 substep) const noexcept
    {
        return mWorld
            .mSweepSegments[static_cast<usize>(mSlot.ContinuousIndex) * mWorld.mSettings.SubstepCount + substep];
    }

    [[nodiscard]] float64 getSpeedBound(uint32 substep) const noexcept
    {
        const SweepSegment& segment = getSegment(substep);
        return math::Length(segment.LinearVelocityWorld) +
               math::Length(segment.AngularVelocityWorld) * mSlot.ContinuousRadius;
    }

    [[nodiscard]] CenterOfMassPose getPose(SweepTime time) const noexcept;
    /// Bound on how far any point of the body moves from `time` to the end of the tick.
    [[nodiscard]] float64 getRemainingReach(SweepTime time) const noexcept;
    /// Advance `inoutTime` while no point of the body moves more than `distance`. Returns whether it reached the end.
    [[nodiscard]] bool advance(float64 distance, SweepTime& inoutTime) const noexcept;
    /// Record the body's pose at each substep boundary and how far its points stray from straight lines between them.
    void recordPath() noexcept;
    /// Measure every static candidate at `time`. Returns false when a query failed.
    [[nodiscard]] bool measure(SweepTime time,
                               float64 maxDistance,
                               bool isFirstPass,
                               SweepState& inoutState,
                               ContinuousDiagnostics& inoutDiagnostics,
                               PassResult& outPass) noexcept;

    RigidWorld& mWorld;
    collision::CollisionReadView& mView;
    uint32 mSlotIndex = 0;
    BodySlot& mSlot;
    float64 mSubstepSeconds = 0.0;
    float64 mTarget = 0.0;
    float64 mHitThreshold = 0.0;
    /// Bound on how far any point of the body moves during the tick; candidates are found within it.
    float64 mReach = 0.0;
    foundation::StaticArray<collision::RigidPose, MAX_SUBSTEP_COUNT + 1> mPathPoses{};
    usize mPathCount = 0;
    float64 mPathDepth = 0.0;
};

CenterOfMassPose RigidWorldContinuous::BodySweep::getPose(SweepTime time) const noexcept
{
    const uint32 substepCount = mWorld.mSettings.SubstepCount;
    if (time.Substep == substepCount)
    {
        return
        {
            .PositionWorld = mSlot.CenterOfMassWorld,
            .OrientationWorld = RigidWorldMotion::ToRotation(mSlot.CenterOfMassOrientationWorld),
        };
    }
    const SweepSegment& segment = getSegment(time.Substep);
    return
    {
        .PositionWorld = segment.StartCenterOfMassWorld + segment.LinearVelocityWorld * time.Seconds,
        .OrientationWorld = internal::IntegrateRotation(RigidWorldMotion::ToRotation(segment.StartOrientationWorld),
                                                        segment.AngularVelocityWorld,
                                                        time.Seconds),
    };
}

float64 RigidWorldContinuous::BodySweep::getRemainingReach(SweepTime time) const noexcept
{
    float64 reach = 0.0;
    for (uint32 substep = time.Substep; substep < mWorld.mSettings.SubstepCount; ++substep)
    {
        const float64 seconds = substep == time.Substep ? mSubstepSeconds - time.Seconds : mSubstepSeconds;
        reach += getSpeedBound(substep) * seconds;
    }
    return reach;
}

bool RigidWorldContinuous::BodySweep::advance(float64 distance, SweepTime& inoutTime) const noexcept
{
    float64 remaining = distance;
    const uint32 substepCount = mWorld.mSettings.SubstepCount;
    while (inoutTime.Substep < substepCount)
    {
        const float64 speed = getSpeedBound(inoutTime.Substep);
        const float64 left = mSubstepSeconds - inoutTime.Seconds;
        if (speed * left <= remaining)
        {
            remaining -= speed * left;
            ++inoutTime.Substep;
            inoutTime.Seconds = 0.0;
            continue;
        }
        inoutTime.Seconds += remaining / speed;
        return false;
    }
    return true;
}

void RigidWorldContinuous::BodySweep::recordPath() noexcept
{
    const uint32 substepCount = mWorld.mSettings.SubstepCount;
    float64 largestTurn = 0.0;
    for (uint32 substep = 0; substep <= substepCount; ++substep)
    {
        mPathPoses[substep] = ToBodyPose(mSlot, getPose({ .Substep = substep }));
        if (substep < substepCount)
        {
            largestTurn =
                math::Max(largestTurn, math::Length(getSegment(substep).AngularVelocityWorld) * mSubstepSeconds);
        }
    }
    // Within a substep a point turns about a fixed axis, so it strays from its chord by at most the arc's sagitta.
    const float64 sagitta = mSlot.ContinuousRadius * (1.0 - math::Cos(largestTurn * 0.5));
    mPathDepth = math::Max(mTarget - sagitta, 0.0);
    mPathCount = largestTurn < MAX_PATH_TURN_RADIANS && mPathDepth > 0.0 ? substepCount + 1 : 0;
}

bool RigidWorldContinuous::BodySweep::measure(SweepTime time,
                                              float64 maxDistance,
                                              bool isFirstPass,
                                              SweepState& inoutState,
                                              ContinuousDiagnostics& inoutDiagnostics,
                                              PassResult& outPass) noexcept
{
    PassResult pass{ .Separation = maxDistance };
    const collision::RigidPose bodyPose = ToBodyPose(mSlot, getPose(time));
    const collision::RigidPose startPose = ToBodyPose(mSlot, getPose({}));
    const foundation::BorrowedView<collision::ColliderHandle> candidates(mWorld.mSweepCandidates.GetData(),
                                                                         mWorld.mSweepCandidates.GetSize());
    uint32 colliderSlot = mSlot.FirstCollider;
    for (uint32 colliderIndex = 0; colliderIndex < mSlot.ColliderCount; ++colliderIndex)
    {
        const RigidWorld::Attachment& attachment = mWorld.mAttachments[colliderSlot];
        colliderSlot = attachment.Next;
        collision::ContactCandidateResult found;
        // Candidates come from the collider's start-of-tick bounds widened by the whole tick's reach.
        if (mView.FindSweepCandidates({ .Collider = attachment.Collider, .ReachMeters = mReach }, candidates, found) !=
            collision::Status::Success)
        {
            return false;
        }
        LUDUS_ASSERT(found.IsComplete == true);
        const collision::RigidPose colliderPose = ComposePose(bodyPose, attachment.Pose);
        foundation::StaticArray<collision::RigidPose, MAX_SUBSTEP_COUNT + 1> pathPoses;
        for (usize index = 0; index < mPathCount; ++index)
        {
            pathPoses[index] = ComposePose(mPathPoses[index], attachment.Pose);
        }
        for (usize candidateIndex = 0; candidateIndex < found.WrittenCount; ++candidateIndex)
        {
            const collision::ColliderHandle other = candidates[candidateIndex];
            const uint32 otherBody = mWorld.mAttachments[other.Slot].Body;
            if (otherBody == mSlotIndex || RigidWorldJoints::IsContactSuppressed(mWorld, mSlotIndex, otherBody) == true)
            {
                continue;
            }
            if (mWorld.mBodies[otherBody].Motion != MotionType::Static)
            {
                inoutState.SkippedMovingCount += isFirstPass == true ? 1U : 0U;
                continue;
            }
            inoutState.CandidateCount += isFirstPass == true ? 1U : 0U;
            ++inoutDiagnostics.MeasurementCount;
            collision::SeparationResult separation;
            if (mView.MeasureSeparation(
                    {
                        .Moving = attachment.Collider,
                        .MovingPoseWorld = colliderPose,
                        .Other = other,
                        .MaxDistanceMeters = maxDistance,
                        .PathPosesWorld =
                            foundation::BorrowedView<const collision::RigidPose>(pathPoses.GetData(), mPathCount),
                        .PathDepthMeters = mPathDepth,
                    },
                    separation) != collision::Status::Success)
            {
                return false;
            }
            if (separation.IsWithinReach == true && separation.SeparationMeters <= mHitThreshold)
            {
                // A collider already this close at the start of the tick is the discrete contacts' to resolve.
                bool isInitialOverlap = time.IsStart();
                if (isInitialOverlap == false)
                {
                    collision::SeparationResult start;
                    ++inoutDiagnostics.MeasurementCount;
                    if (mView.MeasureSeparation(
                            {
                                .Moving = attachment.Collider,
                                .MovingPoseWorld = ComposePose(startPose, attachment.Pose),
                                .Other = other,
                                .MaxDistanceMeters = mHitThreshold,
                            },
                            start) != collision::Status::Success)
                    {
                        return false;
                    }
                    isInitialOverlap = start.IsWithinReach == true && start.SeparationMeters <= mTarget;
                }
                else
                {
                    isInitialOverlap = separation.SeparationMeters <= mTarget;
                }
                if (isInitialOverlap == true)
                {
                    inoutState.InitialOverlapCount += isFirstPass == true ? 1U : 0U;
                    continue;
                }
                // The first contact: keep the closest of the pass's hits, the first found on a tie.
                if (pass.HasHit == false || separation.SeparationMeters < pass.Separation)
                {
                    pass.HasHit = true;
                    pass.Separation = separation.SeparationMeters;
                    pass.MovingCollider = attachment.Collider;
                    pass.Closest = separation;
                    inoutState.HitCollider = other;
                }
                continue;
            }
            if (pass.HasHit == false && separation.SeparationMeters < pass.Separation)
            {
                pass.Separation = separation.SeparationMeters;
            }
        }
    }
    outPass = pass;
    return true;
}

bool RigidWorldContinuous::BodySweep::Run(SweepState& outState, ContinuousDiagnostics& inoutDiagnostics) noexcept
{
    SweepState state
    {
        .Body = { .Owner = mWorld.mOwner, .Slot = mSlotIndex, .Generation = mSlot.Generation },
        .StopSeconds = mWorld.mSettings.TickSeconds,
        .StartPose = mSlot.Pose,
        .StopPose = ToBodyPose(mSlot, getPose({ .Substep = mWorld.mSettings.SubstepCount })),
    };
    mReach = math::Min(getRemainingReach({}) + mHitThreshold, collision::MAX_QUERY_DISTANCE_METERS);
    state.ReachMeters = mReach;
    recordPath();
    SweepTime time{};
    bool isAtEnd = false;
    PassResult pass;
    while (true)
    {
        if (state.PassCount == mWorld.mSettings.Continuous.PassBudget)
        {
            state.Outcome = SweepOutcome::BudgetStop;
            break;
        }
        const float64 maxDistance =
            math::Min(getRemainingReach(time) + mHitThreshold, collision::MAX_QUERY_DISTANCE_METERS);
        if (measure(time, maxDistance, state.PassCount == 0, state, inoutDiagnostics, pass) == false)
        {
            return false;
        }
        ++state.PassCount;
        state.SeparationMeters = pass.Separation;
        if (pass.HasHit == true)
        {
            state.Outcome = SweepOutcome::Hit;
            state.MovingCollider = pass.MovingCollider;
            state.HitNormalWorld = pass.Closest.NormalWorld;
            state.HitPositionWorld = pass.Closest.PositionWorld;
            break;
        }
        // Every active surface is further than the hit threshold, so the body may close the gap to the target.
        isAtEnd = advance(pass.Separation - mTarget, time);
        if (isAtEnd == true)
        {
            state.Outcome = SweepOutcome::Miss;
            break;
        }
    }
    if (state.Outcome != SweepOutcome::Hit)
    {
        state.HitCollider = {};
    }
    if (state.Outcome != SweepOutcome::Miss)
    {
        // Stop the body at the last time proven clear; it keeps its velocities for the next tick's contacts.
        const CenterOfMassPose stop = getPose(time);
        mSlot.CenterOfMassWorld = stop.PositionWorld;
        mSlot.CenterOfMassOrientationWorld = RigidWorldMotion::ToValue(stop.OrientationWorld);
        state.StopSeconds = static_cast<float64>(time.Substep) * mSubstepSeconds + time.Seconds;
        state.StopPose = ToBodyPose(mSlot, stop);
    }
    state.TickFraction = state.StopSeconds / mWorld.mSettings.TickSeconds;
    inoutDiagnostics.PassCount += state.PassCount;
    inoutDiagnostics.InitialOverlapCount += state.InitialOverlapCount;
    inoutDiagnostics.SkippedMovingCount += state.SkippedMovingCount;
    inoutDiagnostics.MissCount += state.Outcome == SweepOutcome::Miss ? 1U : 0U;
    inoutDiagnostics.HitCount += state.Outcome == SweepOutcome::Hit ? 1U : 0U;
    inoutDiagnostics.BudgetStopCount += state.Outcome == SweepOutcome::BudgetStop ? 1U : 0U;
    outState = state;
    return true;
}

bool RigidWorldContinuous::Sweep(RigidWorld& inoutWorld, uint64 tick, StepResult& inoutResult) noexcept
{
    RigidWorld& world = inoutWorld;
    ContinuousDiagnostics diagnostics{ .HasSwept = true, .Tick = tick };
    usize sweepCount = 0;
    uint32 failedSlot = 0;
    bool hasFailed = false;
    {
        collision::CollisionReadView view;
        if (world.mCollision.TryAcquireReadView(view) != collision::Status::Success)
        {
            hasFailed = true;
        }
        for (uint32 slotIndex = 0; slotIndex < world.mBodies.GetSize() && hasFailed == false; ++slotIndex)
        {
            const BodySlot& slot = world.mBodies[slotIndex];
            if (slot.IsLive == false || slot.Continuous == ContinuousMode::Discrete)
            {
                continue;
            }
            BodySweep sweep(world, view, slotIndex);
            if (sweep.Run(world.mSweeps[sweepCount], diagnostics) == false)
            {
                hasFailed = true;
                failedSlot = slotIndex;
                break;
            }
            ++sweepCount;
        }
    }
    if (hasFailed == true)
    {
        world.mPhase = WorldPhase::Faulted;
        world.mFault = FaultReason::ContinuousQueryFailed;
        world.mFaultBody =
        {
            .Owner = world.mOwner,
            .Slot = failedSlot,
            .Generation = world.mBodies[failedSlot].Generation,
        };
        world.mResultCount = 0;
        inoutResult.Result = Status::Faulted;
        inoutResult.Phase = WorldPhase::Faulted;
        inoutResult.Fault = world.mFault;
        inoutResult.FaultBody = world.mFaultBody;
        return true;
    }
    diagnostics.BodyCount = sweepCount;
    world.mSweepCount = sweepCount;
    world.mContinuousDiagnostics = diagnostics;
    return false;
}

Status RigidWorld::TryExportSweeps(foundation::BorrowedView<SweepState> sweepBuffer,
                                   SweepExportResult& outResult) const noexcept
{
    if (IsInitialized() == false)
    {
        return Status::InvalidPhase;
    }
    if (sweepBuffer.IsValid() == false)
    {
        return Status::InvalidArgument;
    }
    SweepExportResult result{ .SweepCount = mSweepCount, .Tick = mContinuousDiagnostics.Tick };
    for (; result.WrittenCount < mSweepCount && result.WrittenCount < sweepBuffer.GetSize(); ++result.WrittenCount)
    {
        sweepBuffer[result.WrittenCount] = mSweeps[result.WrittenCount];
    }
    result.IsComplete = result.WrittenCount == result.SweepCount;
    outResult = result;
    return Status::Success;
}
} // namespace ludus::physics::rigid
