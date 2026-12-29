// One RigidWorld tick: preflight, Commit, Simulate and Publish.
//
// Dynamic bodies use semi-implicit Euler on the COM pose with an implicit gyroscopic term. Thanks to Erin Catto,
// "Numerical Methods", Game Developers Conference 2015, section "Gyroscopic Motion",
// https://box2d.org/files/ErinCatto_NumericalMethods_GDC2015.pdf, for solving the implicit gyroscopic equation in
// the principal frame with Newton's method. Ludus departs from the talk's single backward-Euler Newton step: it
// iterates the implicit midpoint form to convergence, because the backward-Euler step lost 31% of a fast asymmetric
// top's kinetic energy in 10 s, while the midpoint form preserves energy and |L|. Orientations turn by the exact
// rotation of the substep's constant angular velocity.

#include "internal/rigid_world_contacts.h"
#include "internal/rigid_world_continuous.h"
#include "internal/rigid_world_joints.h"
#include "internal/rigid_world_motion.h"
#include "internal/rigid_world_sensors.h"
#include "internal/rigid_world_sleep.h"
#include "internal/rigid_world_solver.h"

#include "internal/rigid_math.h"

#if defined(LUDUS_PHYSICS_WORKLOAD_PROBES)
#    include "../../benchmarks/workload.h"
#endif

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/math/scalar.hpp>

namespace ludus::physics::rigid
{
namespace
{
namespace math = foundation::math;
using internal::Matrix3x3;
using internal::Rotation;

/// Most Newton iterations of the gyroscopic solve; each substep converges quadratically within a few.
constexpr uint32 MAX_GYROSCOPIC_ITERATIONS = 8;
/// Newton correction, relative to the angular speed, at which the gyroscopic solve stops.
constexpr float64 GYROSCOPIC_RELATIVE_TOLERANCE = 1.0e-14;
} // namespace

Rotation RigidWorldMotion::GetBodyRotation(const BodySlot& slot) noexcept
{
    return internal::Normalize(internal::Multiply(ToRotation(slot.CenterOfMassOrientationWorld),
                                                  internal::Conjugate(ToRotation(slot.BodyFromCenterOfMass))));
}

collision::RigidPose RigidWorldMotion::ComputeBodyPose(const BodySlot& slot) noexcept
{
    const Rotation body = GetBodyRotation(slot);
    return
    {
        .PositionWorld = slot.CenterOfMassWorld - internal::Rotate(body, slot.CenterOfMassBody),
        .OrientationWorld = internal::Narrow(body),
    };
}

void RigidWorldMotion::PlaceCenterOfMass(BodySlot& inoutSlot, const collision::RigidPose& pose) noexcept
{
    const Rotation body = internal::WidenNormalized(pose.OrientationWorld);
    inoutSlot.CenterOfMassWorld = pose.PositionWorld + internal::Rotate(body, inoutSlot.CenterOfMassBody);
    inoutSlot.CenterOfMassOrientationWorld =
        ToValue(internal::Normalize(internal::Multiply(body, ToRotation(inoutSlot.BodyFromCenterOfMass))));
}

math::Vector3d RigidWorldMotion::ApplyInverseInertia(const BodySlot& slot, math::Vector3d value) noexcept
{
    if (slot.Motion != MotionType::Dynamic)
    {
        return {};
    }
    const Rotation orientation = ToRotation(slot.CenterOfMassOrientationWorld);
    const math::Vector3d valueCom = internal::Rotate(internal::Conjugate(orientation), value);
    const math::Vector3d resultCom{valueCom.X / slot.PrincipalMoments.X,
                                   valueCom.Y / slot.PrincipalMoments.Y,
                                   valueCom.Z / slot.PrincipalMoments.Z};
    return internal::Rotate(orientation, resultCom);
}

BodyState RigidWorldMotion::MakeState(const RigidWorld& world, uint32 slotIndex) noexcept
{
    const BodySlot& slot = world.mBodies[slotIndex];
    BodyState state
    {
        .Body = { .Owner = world.mOwner, .Slot = slotIndex, .Generation = slot.Generation },
        .Binding = slot.Binding,
        .Motion = slot.Motion,
        .Pose = slot.Pose,
        .PreviousPose = slot.PreviousPose,
        .CenterOfMassWorld = slot.CenterOfMassWorld,
        .LinearVelocityWorld = slot.LinearVelocityWorld,
        .AngularVelocityWorld = slot.AngularVelocityWorld,
    };
    state.IsSleeping = slot.IsSleeping;
    if (slot.Motion == MotionType::Dynamic)
    {
        const Rotation orientation = ToRotation(slot.CenterOfMassOrientationWorld);
        const math::Vector3d angularCom = internal::Rotate(internal::Conjugate(orientation), slot.AngularVelocityWorld);
        const math::Vector3d momentumCom = math::Hadamard(slot.PrincipalMoments, angularCom);
        state.KineticEnergyJoules = 0.5 * (slot.MassKilograms * math::LengthSquared(slot.LinearVelocityWorld) +
                                           math::Dot(angularCom, momentumCom));
        state.AngularMomentumWorld = internal::Rotate(orientation, momentumCom);
    }
    return state;
}

Status RigidWorldMotion::PoseColliders(RigidWorld& inoutWorld, const BodySlot& slot) noexcept
{
    const internal::Rotation body = internal::WidenNormalized(slot.Pose.OrientationWorld);
    uint32 colliderSlot = slot.FirstCollider;
    for (uint32 index = 0; index < slot.ColliderCount; ++index)
    {
        const RigidWorld::Attachment& attachment = inoutWorld.mAttachments[colliderSlot];
        const internal::Rotation local = internal::WidenNormalized(attachment.Pose.OrientationBody);
        const collision::RigidPose pose
        {
            .PositionWorld = slot.Pose.PositionWorld + internal::Rotate(body, attachment.Pose.PositionBody),
            .OrientationWorld = internal::Narrow(internal::Normalize(internal::Multiply(body, local))),
        };
        const collision::Status moved = inoutWorld.mCollision.TrySetColliderPose(attachment.Collider, pose);
        if (moved != collision::Status::Success)
        {
            return ToRigidStatus(moved);
        }
        colliderSlot = attachment.Next;
    }
    return Status::Success;
}

namespace
{
using BodySlot = RigidWorldMotion::BodySlot;

/// Express a command vector in world axes at the body's application pose.
math::Vector3d ToWorldAxes(CommandFrame frame, const collision::RigidPose& pose, math::Vector3d value) noexcept
{
    return frame == CommandFrame::World ? value
                                        : internal::Rotate(internal::WidenNormalized(pose.OrientationWorld), value);
}

/// Express a command point as a world position at the body's application pose.
math::Vector3d ToWorldPoint(CommandFrame frame, const collision::RigidPose& pose, math::Vector3d point) noexcept
{
    return frame == CommandFrame::World
               ? point
               : pose.PositionWorld + internal::Rotate(internal::WidenNormalized(pose.OrientationWorld), point);
}

/// Whether a slot's motion state is finite and its COM inside the coordinate envelope.
FaultReason CheckState(const BodySlot& slot) noexcept
{
    const RigidWorldMotion::RotationValue& orientation = slot.CenterOfMassOrientationWorld;
    const bool isFinite = math::IsFinite(slot.CenterOfMassWorld) == true &&
                          math::IsFinite(slot.LinearVelocityWorld) == true &&
                          math::IsFinite(slot.AngularVelocityWorld) == true && math::IsFinite(orientation.X) == true &&
                          math::IsFinite(orientation.Y) == true && math::IsFinite(orientation.Z) == true &&
                          math::IsFinite(orientation.W) == true;
    if (isFinite == false)
    {
        return FaultReason::NonFiniteState;
    }
    return internal::ValidatePosition(slot.CenterOfMassWorld) == Status::Success ? FaultReason::None
                                                                                 : FaultReason::LeftCoordinateEnvelope;
}

/// Angular velocity after one substep of explicit torque and the implicit-midpoint gyroscopic term, in the COM frame.
///
/// Solves `I (w2 - w1) + h wm x (I wm) = 0` with `wm = (w1 + w2) / 2` by Newton's method from `w2 = w1`. The
/// implicit midpoint rule preserves the quadratic invariants of the torque-free Euler equations, kinetic energy and
/// the magnitude of angular momentum, up to the Newton tolerance.
math::Vector3d IntegrateAngularVelocity(const BodySlot& slot,
                                        math::Vector3d angularCom,
                                        math::Vector3d torqueCom,
                                        float64 seconds) noexcept
{
    const math::Vector3d moments = slot.PrincipalMoments;
    const math::Vector3d driven =
        angularCom +
        math::Vector3d{torqueCom.X / moments.X, torqueCom.Y / moments.Y, torqueCom.Z / moments.Z} * seconds;
    const Matrix3x3 inertia = internal::MakeDiagonal(moments);
    const float64 tolerance = GYROSCOPIC_RELATIVE_TOLERANCE * internal::GetMaxMagnitude(driven);
    math::Vector3d next = driven;
    for (uint32 iteration = 0; iteration < MAX_GYROSCOPIC_ITERATIONS; ++iteration)
    {
        const math::Vector3d midpoint = (driven + next) * 0.5;
        const math::Vector3d momentum = math::Hadamard(moments, midpoint);
        const math::Vector3d residual =
            math::Hadamard(moments, next - driven) + math::Cross(midpoint, momentum) * seconds;
        // d/dw2 of the residual: I + h / 2 (skew(wm) I - skew(I wm)).
        const Matrix3x3 jacobian =
            internal::Add(inertia,
                          internal::Scale(internal::Add(internal::Multiply(internal::MakeSkew(midpoint), inertia),
                                                        internal::Scale(internal::MakeSkew(momentum), -1.0)),
                                          0.5 * seconds));
        math::Vector3d correction{};
        if (internal::TrySolve(jacobian, residual, correction) == false)
        {
            break;
        }
        next = next - correction;
        if (internal::GetMaxMagnitude(correction) <= tolerance)
        {
            break;
        }
    }
    return next;
}

/// Velocity half of a dynamic substep: gravity, force, torque and the gyroscopic term.
void IntegrateDynamicVelocity(BodySlot& inoutSlot, math::Vector3d gravityWorld, float64 seconds) noexcept
{
    const math::Vector3d acceleration =
        gravityWorld * inoutSlot.GravityScale + inoutSlot.ForceWorld * inoutSlot.InverseMass;
    inoutSlot.LinearVelocityWorld = inoutSlot.LinearVelocityWorld + acceleration * seconds;
    const Rotation orientation = RigidWorldMotion::ToRotation(inoutSlot.CenterOfMassOrientationWorld);
    const Rotation inverse = internal::Conjugate(orientation);
    const math::Vector3d angularCom =
        IntegrateAngularVelocity(inoutSlot,
                                 internal::Rotate(inverse, inoutSlot.AngularVelocityWorld),
                                 internal::Rotate(inverse, inoutSlot.TorqueWorld),
                                 seconds);
    inoutSlot.AngularVelocityWorld = internal::Rotate(orientation, angularCom);
}

/// Pose half of a dynamic or kinematic substep: the COM moves by the velocity and turns by the exact rotation.
void IntegratePose(BodySlot& inoutSlot, float64 seconds) noexcept
{
    inoutSlot.CenterOfMassWorld = inoutSlot.CenterOfMassWorld + inoutSlot.LinearVelocityWorld * seconds;
    inoutSlot.CenterOfMassOrientationWorld = RigidWorldMotion::ToValue(
        internal::IntegrateRotation(RigidWorldMotion::ToRotation(inoutSlot.CenterOfMassOrientationWorld),
                                    inoutSlot.AngularVelocityWorld,
                                    seconds));
}
} // namespace

bool RigidWorldMotion::CheckFault(RigidWorld& inoutWorld, StepResult& inoutResult) noexcept
{
    RigidWorld& world = inoutWorld;
    for (uint32 slotIndex = 0; slotIndex < world.mBodies.GetSize(); ++slotIndex)
    {
        const BodySlot& slot = world.mBodies[slotIndex];
        if (slot.IsLive == false || slot.Motion == MotionType::Static)
        {
            continue;
        }
        const FaultReason fault = CheckState(slot);
        if (fault == FaultReason::None)
        {
            continue;
        }
        world.mPhase = WorldPhase::Faulted;
        world.mFault = fault;
        world.mFaultBody = { .Owner = world.mOwner, .Slot = slotIndex, .Generation = slot.Generation };
        world.mResultCount = 0;
        inoutResult.Result = Status::Faulted;
        inoutResult.Phase = WorldPhase::Faulted;
        inoutResult.Fault = fault;
        inoutResult.FaultBody = world.mFaultBody;
        return true;
    }
    return false;
}

StepResult RigidWorldMotion::Step(RigidWorld& inoutWorld) noexcept
{
    RigidWorld& world = inoutWorld;
    StepResult result{ .Phase = world.mPhase };
    if (world.IsInitialized() == false)
    {
        result.Result = Status::InvalidPhase;
        return result;
    }
    if (world.mPhase == WorldPhase::Faulted)
    {
        result.Result = Status::Faulted;
        result.Fault = world.mFault;
        result.FaultBody = world.mFaultBody;
        return result;
    }
    if (world.mCollision.GetReaderCount() > 0)
    {
        result.Result = Status::InvalidPhase;
        return result;
    }
    // Every table was reserved at initialization with the admitted maxima: the results table holds as many entries
    // as the pending table, so nothing below can run out of storage.
#if defined(LUDUS_PHYSICS_WORKLOAD_PROBES)
    benchmark::Times = {};
    const uint64 started = benchmark::NowTicks();
#endif
    const uint64 tick = world.mNextTick;
    const float64 tickSeconds = world.mSettings.TickSeconds;

    // Detection comes before any mutation. It reads the poses the last tick published and writes only scratch, so
    // a tick whose contacts do not fit the reserved tables ends here with no pose, velocity, command or cached
    // contact changed. Preview this tick's joint changes for both discrete detection and continuous sweeps.
    const bool hasContacts = world.mSettings.MaxContactPairs > 0;
    if (hasContacts == true || world.mContinuousBodyCount > 0)
    {
        RigidWorldJoints::PrepareContactFilter(world);
    }
    // The solver's rows and islands are counted in the same phase, from the same contacts, so their exhaustion is
    // reported before anything changes too.
    const bool isSolving = RigidWorldSolver::IsSolving(world);
    if (hasContacts == true)
    {
        world.mPhase = WorldPhase::Detect;
        Status detection = RigidWorldContacts::Detect(world, tick);
        if (detection == Status::Success && isSolving == true)
        {
            detection = RigidWorldSolver::Plan(world);
        }
        if (detection == Status::Success)
        {
            RigidWorldContacts::Match(world);
        }
        world.mPhase = WorldPhase::Idle;
        if (detection != Status::Success)
        {
            result.Result = detection;
            result.Phase = WorldPhase::Idle;
            if (detection == Status::CapacityExceeded)
            {
                result.ExhaustedTable = world.mContactDiagnostics.ExhaustedTable;
                result.RequiredCount = world.mContactDiagnostics.RequiredCount;
            }
            return result;
        }
    }

#if defined(LUDUS_PHYSICS_WORKLOAD_PROBES)
    const uint64 detected = benchmark::NowTicks();
    benchmark::Times.Detection = detected - started;
#endif
    world.mPhase = WorldPhase::Commit;
    for (BodySlot& slot : world.mBodies)
    {
        // A kinematic body that reached its target last tick rests there unless this tick moves it again.
        if (slot.IsLive == true && slot.IsFollowingTarget == true)
        {
            slot.LinearVelocityWorld = {};
            slot.AngularVelocityWorld = {};
            slot.IsFollowingTarget = false;
        }
    }
    usize committed = 0;
    usize resultCount = 0;
    RigidWorldJoints::BeginTick(world);
    while (committed < world.mPendingCount && world.mPending[committed].Key.TargetTick == tick)
    {
        const RigidWorld::PendingCommand& command = world.mPending[committed];
        ++committed;
        CommandResult& commandResult = world.mResults[resultCount];
        commandResult =
        {
            .Key = command.Key,
            .Kind = command.Kind,
            .Body = command.Body,
            .Joint = command.Joint,
        };
        ++resultCount;
        if (command.Kind == CommandKind::CreateJoint || command.Kind == CommandKind::DestroyJoint)
        {
            commandResult.Outcome = RigidWorldJoints::ApplyCommand(world, command);
            if (commandResult.Outcome == CommandOutcome::Applied)
            {
                ++result.AppliedCommandCount;
            }
            else
            {
                ++result.UnappliedCommandCount;
            }
            continue;
        }
        BodySlot* slotOrNull = world.findLive(command.Body);
        if (slotOrNull == nullptr)
        {
            commandResult.Outcome = CommandOutcome::BodyDestroyed;
            ++result.UnappliedCommandCount;
            continue;
        }
        BodySlot& slot = *slotOrNull;
        ++result.AppliedCommandCount;
        switch (command.Kind)
        {
            case CommandKind::CreateJoint:
            case CommandKind::DestroyJoint:
                break;
            case CommandKind::Force: {
                const math::Vector3d force = ToWorldAxes(command.Frame, slot.Pose, command.Linear);
                math::Vector3d torque = ToWorldAxes(command.Frame, slot.Pose, command.Angular);
                if (command.HasApplicationPoint == true)
                {
                    const math::Vector3d point = ToWorldPoint(command.Frame, slot.Pose, command.ApplicationPoint);
                    torque = torque + math::Cross(point - slot.CenterOfMassWorld, force);
                }
                if (force != math::Vector3d{} || torque != math::Vector3d{})
                {
                    RigidWorldSleep::MarkWake(world, command.Body, SleepWakeReason::Force);
                }
                slot.ForceWorld = slot.ForceWorld + force;
                slot.TorqueWorld = slot.TorqueWorld + torque;
                break;
            }
            case CommandKind::Impulse: {
                const math::Vector3d linear = ToWorldAxes(command.Frame, slot.Pose, command.Linear);
                math::Vector3d angular = ToWorldAxes(command.Frame, slot.Pose, command.Angular);
                if (command.HasApplicationPoint == true)
                {
                    const math::Vector3d point = ToWorldPoint(command.Frame, slot.Pose, command.ApplicationPoint);
                    angular = angular + math::Cross(point - slot.CenterOfMassWorld, linear);
                }
                if (linear != math::Vector3d{} || angular != math::Vector3d{})
                {
                    RigidWorldSleep::MarkWake(world, command.Body, SleepWakeReason::Force);
                }
                slot.LinearVelocityWorld = slot.LinearVelocityWorld + linear * slot.InverseMass;
                slot.AngularVelocityWorld = slot.AngularVelocityWorld + ApplyInverseInertia(slot, angular);
                break;
            }
            case CommandKind::KinematicTarget: {
                if (slot.HasTarget == true)
                {
                    world.mResults[slot.TargetResult].Outcome = CommandOutcome::Superseded;
                    --result.AppliedCommandCount;
                    ++result.UnappliedCommandCount;
                }
                const Rotation target = internal::WidenNormalized(command.TargetPose.OrientationWorld);
                slot.TargetCenterOfMassWorld =
                    command.TargetPose.PositionWorld + internal::Rotate(target, slot.CenterOfMassBody);
                const Rotation targetCom =
                    internal::Normalize(internal::Multiply(target, ToRotation(slot.BodyFromCenterOfMass)));
                slot.TargetOrientationWorld = ToValue(targetCom);
                slot.LinearVelocityWorld =
                    (slot.TargetCenterOfMassWorld - slot.CenterOfMassWorld) * (1.0 / tickSeconds);
                slot.AngularVelocityWorld =
                    internal::GetShortestArcVelocity(ToRotation(slot.CenterOfMassOrientationWorld),
                                                     targetCom,
                                                     tickSeconds);
                slot.HasTarget = true;
                slot.TargetResult = static_cast<uint32>(resultCount - 1);
                break;
            }
        }
    }
    // Committed commands leave the pending table; the rest keep their order.
    for (usize index = committed; index < world.mPendingCount; ++index)
    {
        world.mPending[index - committed] = world.mPending[index];
    }
    world.mPendingCount -= committed;
    RigidWorldSleep::Prepare(world, isSolving);

    // Soft Step: each substep integrates velocities, warm starts, solves with the soft bias, integrates poses and
    // relaxes without the bias; restitution follows the last substep. Without contacts to solve, each body's
    // sequence of operations is the integrator's alone.
    world.mPhase = WorldPhase::Simulate;
    const uint32 substepCount = world.mSettings.SubstepCount;
    const float64 substepSeconds = tickSeconds / static_cast<float64>(substepCount);
    const ContactSolverSettings& solver = world.mSettings.Solver;
    if (isSolving == true)
    {
        RigidWorldSolver::Prepare(world);
    }
    usize extraImpactPassCount = 0;
    const bool isSweeping = world.mContinuousBodyCount > 0;
    if (isSweeping == true)
    {
        RigidWorldContinuous::BeginTick(world);
    }
    for (uint32 substep = 0; substep < substepCount; ++substep)
    {
        for (BodySlot& slot : world.mBodies)
        {
            if (slot.IsLive == true && slot.Motion == MotionType::Dynamic && slot.IsSleeping == false)
            {
                IntegrateDynamicVelocity(slot, world.mSettings.GravityWorld, substepSeconds);
            }
        }
        const bool hasJoints = world.mJoints.GetSize() > 0;
        if (hasJoints == true)
        {
            RigidWorldJoints::PrepareSubstep(world, substepSeconds);
        }
        if (isSolving == true)
        {
            extraImpactPassCount += RigidWorldSolver::BeginSubstep(world);
        }
        if (isSolving == true || hasJoints == true)
        {
            for (uint32 iteration = 0; iteration < solver.IterationCount; ++iteration)
            {
                if (isSolving == true)
                {
                    RigidWorldSolver::SolvePass(world, true);
                }
                if (hasJoints == true)
                {
                    RigidWorldJoints::SolvePass(world, true);
                }
            }
            if (hasJoints == true)
            {
                RigidWorldJoints::SampleReaction(world, substepSeconds);
            }
            if (isSolving == true)
            {
                RigidWorldSolver::SampleTrace(world, substep, internal::SolverPhase::Solve);
            }
            // A nonfinite impulse must fault before it reaches a pose, whose rotation it would make unnormalizable.
            if (CheckFault(world, result) == true)
            {
                return result;
            }
        }
        for (BodySlot& slot : world.mBodies)
        {
            if (slot.IsLive == true && slot.Motion != MotionType::Static && slot.IsSleeping == false)
            {
                if (slot.Continuous != ContinuousMode::Discrete)
                {
                    RigidWorldContinuous::RecordSegment(world, slot, substep);
                }
                IntegratePose(slot, substepSeconds);
            }
        }
        if (isSolving == true)
        {
            RigidWorldSolver::UpdateBodyDeltas(world);
        }
        if (isSolving == true || hasJoints == true)
        {
            for (uint32 iteration = 0; iteration < solver.RelaxIterationCount; ++iteration)
            {
                if (isSolving == true)
                {
                    RigidWorldSolver::SolvePass(world, false);
                }
                if (hasJoints == true)
                {
                    RigidWorldJoints::SolvePass(world, false);
                }
            }
            if (hasJoints == true)
            {
                RigidWorldJoints::SampleReaction(world, substepSeconds);
            }
            if (isSolving == true)
            {
                RigidWorldSolver::SampleTrace(world, substep, internal::SolverPhase::Relax);
            }
        }
        if (CheckFault(world, result) == true)
        {
            return result;
        }
    }
    if (isSolving == true)
    {
        SolverDiagnostics residuals = RigidWorldSolver::EvaluateResiduals(world);
        residuals.ExtraImpactPassCount = extraImpactPassCount;
        RigidWorldSolver::ApplyRestitution(world);
        if (CheckFault(world, result) == true)
        {
            return result;
        }
        RigidWorldSolver::Finish(world, tick, residuals);
    }
    // Continuous bodies are swept along the motion just integrated and stopped where the sweep proves they must.
    if (isSweeping == true && RigidWorldContinuous::Sweep(world, tick, result) == true)
    {
        return result;
    }

#if defined(LUDUS_PHYSICS_WORKLOAD_PROBES)
    const uint64 simulated = benchmark::NowTicks();
    benchmark::Times.Simulation = simulated - detected;
#endif
    world.mPhase = WorldPhase::Publish;
    for (uint32 slotIndex = 0; slotIndex < world.mBodies.GetSize(); ++slotIndex)
    {
        BodySlot& slot = world.mBodies[slotIndex];
        if (slot.IsLive == false)
        {
            continue;
        }
        slot.PreviousPose = slot.Pose;
        if (slot.Motion == MotionType::Static || slot.IsSleeping == true)
        {
            continue;
        }
        if (slot.HasTarget == true)
        {
            // The target defines the pose at the end of the tick; remove the substeps' rounding.
            slot.CenterOfMassWorld = slot.TargetCenterOfMassWorld;
            slot.CenterOfMassOrientationWorld = slot.TargetOrientationWorld;
            slot.HasTarget = false;
            slot.IsFollowingTarget = true;
        }
        slot.Pose = ComputeBodyPose(slot);
        slot.ForceWorld = {};
        slot.TorqueWorld = {};
        if (PoseColliders(world, slot) != Status::Success)
        {
            world.mPhase = WorldPhase::Faulted;
            world.mFault = FaultReason::ColliderUpdateFailed;
            world.mFaultBody = { .Owner = world.mOwner, .Slot = slotIndex, .Generation = slot.Generation };
            world.mResultCount = 0;
            result.Result = Status::Faulted;
            result.Phase = WorldPhase::Faulted;
            result.Fault = world.mFault;
            result.FaultBody = world.mFaultBody;
            return result;
        }
    }
    const Status sensors = RigidWorldSensors::Publish(world, result.RequiredCount);
    if (sensors != Status::Success)
    {
        world.mPhase = WorldPhase::Faulted;
        world.mFault =
            sensors == Status::CapacityExceeded ? FaultReason::SensorCapacityExceeded : FaultReason::SensorQueryFailed;
        world.mResultCount = 0;
        result.Result = Status::Faulted;
        result.Phase = WorldPhase::Faulted;
        result.Fault = world.mFault;
        return result;
    }
    RigidWorldJoints::Publish(world, substepSeconds);
    RigidWorldSleep::Publish(world);
    world.mResultCount = resultCount;
    if (hasContacts == true)
    {
        RigidWorldContacts::Publish(world, tick);
    }
    ++world.mNextTick;
    ++world.mEpoch;
    world.mPhase = WorldPhase::Idle;
    result.Result = Status::Success;
    result.Phase = WorldPhase::Idle;
#if defined(LUDUS_PHYSICS_WORKLOAD_PROBES)
    benchmark::Times.Publication = benchmark::NowTicks() - simulated;
#endif
    result.Tick = tick;
    return result;
}
} // namespace ludus::physics::rigid
