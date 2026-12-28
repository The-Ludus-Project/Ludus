#pragma once

#include <ludus/foundation/base/types.h>

#include <ludus/foundation/identity/handle.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/physics/rigid/body.h>

namespace ludus::physics::rigid
{
/// Type domain of one joint incarnation in a RigidWorld.
struct JointHandleTag;

/// Nonowning joint identity. The owning world validates its slot and generation.
using JointHandle = foundation::identity::Handle<JointHandleTag>;

/// Largest number of reserved joint slots in a rigid world.
inline constexpr uint32 MAX_RIGID_WORLD_JOINTS = 65536;

/// Most scalar rows that a single joint can contribute per solve pass.
inline constexpr usize MAX_ROWS_PER_JOINT = 7;

/// Default joint response frequency, in hertz.
inline constexpr float64 DEFAULT_JOINT_HERTZ = 20.0;

/// Which relative motion a joint leaves free. Hinge and slider use the local +X frame axis.
enum class JointKind : uint8
{
    Distance, ///< One fixed anchor separation, or coincident anchors when the distance is zero.
    Ball,     ///< Coincident anchors, with all three rotations free.
    Fixed,    ///< Coincident anchors and coincident frame orientations.
    Hinge,    ///< Coincident anchors and aligned +X axes, with twist free.
    Slider,   ///< Coincident frame orientations, with translation along +X free.
};

/// Optional hard range on a hinge's signed twist or a slider's signed displacement.
struct JointLimit final
{
    /// Whether the range participates. Supported by Hinge and Slider.
    bool IsEnabled = false;
    /// Inclusive lower bound, in radians for hinge or meters for slider.
    float64 Lower = 0;
    /// Inclusive upper bound, in radians for hinge or meters for slider.
    float64 Upper = 0;
};

/// Velocity drive for the free hinge or slider axis.
struct JointMotor final
{
    /// Signed target speed, in radians or meters per second; positive moves the second frame along the first's +X axis.
    float64 TargetSpeed = 0;
    /// Positive torque (hinge, N·m) or force (slider, N); zero disables the drive.
    float64 MaximumEffort = 0;
};

/// Authored constraint descriptor copied by the command queue.
struct JointDescription final
{
    /// Set of relative axes constrained by the solver.
    JointKind Kind = JointKind::Distance;
    /// Live first endpoint. At least one endpoint must be dynamic.
    BodyHandle FirstBody{};
    /// Live second endpoint, distinct from FirstBody, or canonical null when IsSecondWorld.
    BodyHandle SecondBody{};
    /// First anchor and local-to-body joint orientation.
    BodyLocalPose FirstFrame{};
    /// Second anchor and local-to-body joint orientation. In world space when IsSecondWorld.
    BodyLocalPose SecondFrame{};
    /// Interpret SecondFrame as a fixed world anchor and reference frame.
    bool IsSecondWorld = false;
    /// Rest separation, in meters, for Distance. Zero makes the anchors coincident.
    float64 DistanceMeters = 0;
    /// Range of the free coordinate for Hinge and Slider.
    JointLimit Limit{};
    /// Drive of the free coordinate for Hinge and Slider.
    JointMotor Motor{};
    /// Positive natural frequency in hertz. The solve clamps it relative to the substep rate.
    float64 Hertz = DEFAULT_JOINT_HERTZ;
    /// Positive dimensionless damping ratio.
    float64 DampingRatio = 1;
    /// Positive peak linear row force at which the joint breaks, in newtons; zero disables this threshold.
    float64 BreakForceNewtons = 0;
    /// Positive peak angular row torque at which the joint breaks, in newton meters; zero disables this threshold.
    float64 BreakTorqueNewtonMeters = 0;
    /// Allow solid collisions between the two bodies by default. If any active joint between them sets this
    /// to false, its activation tick retires existing contacts and skips solid contacts and static sweeps.
    /// Replace the joint to change the setting. Once the last suppressing joint is removed, eligible contacts
    /// start fresh on the removal tick (the next tick after a break). Sensors and world anchors are unaffected.
    bool ShouldCollideConnected = true;
};

/// Joint geometry, residuals, and the break event from one completed fixed tick.
struct JointState final
{
    /// Joint incarnation during the tick. The handle may have expired since publication.
    JointHandle Joint{};
    /// First endpoint.
    BodyHandle FirstBody{};
    /// Second endpoint; null for a world frame.
    BodyHandle SecondBody{};
    /// Authored joint kind.
    JointKind Kind = JointKind::Distance;
    /// First anchor after integration, in world meters.
    foundation::math::Vector3d AnchorFirstWorld{};
    /// Second anchor after integration, in world meters.
    foundation::math::Vector3d AnchorSecondWorld{};
    /// Maximum absolute constrained positional component, meters.
    float64 MaximumLinearErrorMeters = 0;
    /// Maximum absolute constrained rotational component, radians.
    float64 MaximumAngularErrorRadians = 0;
    /// Maximum velocity residual across admitted linear rows, meters per second.
    float64 MaximumLinearResidualMetersPerSecond = 0;
    /// Maximum velocity residual across admitted angular rows, radians per second.
    float64 MaximumAngularResidualRadiansPerSecond = 0;
    /// Largest magnitude of any sampled linear row impulse divided by substep duration, newtons.
    float64 PeakForceNewtons = 0;
    /// Largest magnitude of any sampled angular row impulse divided by substep duration, newton meters.
    float64 PeakTorqueNewtonMeters = 0;
    /// A degenerate axis needed its fallback or a row had no usable effective mass.
    bool HasSingularAxis = false;
    /// The velocity motor reached its effort bound during the tick.
    bool IsMotorSaturated = false;
    /// A threshold was exceeded this tick. This event appears once and retires the joint at the next commit.
    bool HasBroken = false;
};

/// Completion of a bounded joint snapshot copy.
struct JointExportResult final
{
    /// Most recently completed tick, meaningful after the first successful Step.
    uint64 Tick = 0;
    /// Total joint records in the last completed tick.
    usize JointCount = 0;
    /// Records written in joint-slot order.
    usize WrittenCount = 0;
    /// True when the destination admitted every record.
    bool IsComplete = true;
};
} // namespace ludus::physics::rigid
