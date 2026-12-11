// Physics P3 acceptance runs the game-facing RigidWorld API from the native SDK.
#include "rigid_qualification_support.hpp"

#include <ludus/foundation/containers/sort.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/physics/rigid/checkpoint.h>
#include <ludus/physics/rigid/joints.h>

namespace
{
using namespace ludus::sdk_rigid_test;

constexpr uint32 P3_JOINT_SLOTS = 8;
constexpr uint32 P3_ROUTE_TICKS = 56;
constexpr uint32 P3_RELEASE_TICK = 14;
constexpr uint32 P3_REATTACH_TICK = 28;
constexpr uint32 P3_SECOND_RELEASE_TICK = 42;
constexpr float64 P3_JOINT_RESIDUAL_METERS = 0.035;
constexpr float64 P3_VELOCITY_TOLERANCE = 1.0e-9;

struct AttachmentTrace final
{
    StaticArray<uint64, P3_ROUTE_TICKS> Hashes{};
    rigid::JointHandle FirstJoint{};
    rigid::JointHandle SecondJoint{};
    float64 MaximumAnchorErrorMeters = 0;
    float64 ReleasedSpeedMetersPerSecond = 0;
    bool IsPassing = false;
};

AttachmentTrace TraceAttachment(uint32 ticksPerFrame) noexcept
{
    constexpr float64 DISTANCE_METERS = 1;
    constexpr float64 HANDLE_METERS_PER_TICK = 0.01;
    constexpr float64 MOVING_MINIMUM_METERS_PER_SECOND = 0.1;
    AttachmentTrace trace;
    Scene scene;
    if (scene.Initialize({ .GravityWorld = {}, .MaxJoints = P3_JOINT_SLOTS }) == false)
    {
        return trace;
    }
    const collision::ShapeHandle sphere = scene.AddShape(collision::MakeSphereShape(0.2));
    const rigid::BodyHandle handle = scene.Add({ .Motion = rigid::MotionType::Kinematic, .Shape = sphere });
    const rigid::BodyHandle follower = scene.Add(
    {
        .Shape = sphere,
        .Pose =
        {
            .PositionWorld = {DISTANCE_METERS, 0, 0},
        },
    });
    const rigid::JointDescription joint
    {
        .Kind = rigid::JointKind::Distance,
        .FirstBody = handle,
        .SecondBody = follower,
        .DistanceMeters = DISTANCE_METERS,
    };
    rigid::JointHandle live;
    Vector3d releasedVelocityWorld{};
    while (scene.World.GetNextTick() < P3_ROUTE_TICKS)
    {
        for (uint32 update = 0; update < ticksPerFrame && scene.World.GetNextTick() < P3_ROUTE_TICKS; ++update)
        {
            const uint64 tick = scene.World.GetNextTick();
            if (tick == 0 || tick == P3_REATTACH_TICK)
            {
                if (scene.World.TryEnqueueCreateJoint({ .Key = { .TargetTick = tick }, .Description = joint }, live) !=
                    rigid::Status::Success)
                {
                    return trace;
                }
                (tick == 0 ? trace.FirstJoint : trace.SecondJoint) = live;
            }
            if (tick == P3_RELEASE_TICK || tick == P3_SECOND_RELEASE_TICK)
            {
                releasedVelocityWorld = scene.GetState(follower).LinearVelocityWorld;
                trace.ReleasedSpeedMetersPerSecond = math::Length(releasedVelocityWorld);
                if (trace.ReleasedSpeedMetersPerSecond < MOVING_MINIMUM_METERS_PER_SECOND ||
                    scene.World.TryEnqueueDestroyJoint({ .Key = { .TargetTick = tick }, .Joint = live }) !=
                        rigid::Status::Success)
                {
                    return trace;
                }
            }
            const float64 targetWorld = static_cast<float64>(tick + 1) * HANDLE_METERS_PER_TICK;
            if (scene.World.TrySetKinematicTarget(
            {
                .Key = { .TargetTick = tick, .Sequence = 1 },
                .Body = handle,
                .TargetPose = { .PositionWorld = {targetWorld, 0, 0} },
            }) != rigid::Status::Success)
            {
                return trace;
            }
            scene.Step();
            trace.Hashes[tick] = scene.World.ComputeStateHash();
            rigid::JointState sample{};
            rigid::JointExportResult exported;
            if (scene.World.TryExportJoints({&sample, 1}, exported) != rigid::Status::Success ||
                exported.IsComplete == false || exported.Tick != tick)
            {
                return trace;
            }
            const rigid::BodyState state = scene.GetState(follower);
            const bool isAttached =
                tick < P3_RELEASE_TICK || (tick >= P3_REATTACH_TICK && tick < P3_SECOND_RELEASE_TICK);
            if (isAttached == true)
            {
                const float64 error =
                    math::Abs(math::Length(state.Pose.PositionWorld - scene.GetState(handle).Pose.PositionWorld) -
                              DISTANCE_METERS);
                trace.MaximumAnchorErrorMeters = math::Max(trace.MaximumAnchorErrorMeters, error);
                if (exported.JointCount != 1 || sample.Joint != live ||
                    math::Abs(sample.MaximumLinearErrorMeters - error) > P3_VELOCITY_TOLERANCE)
                {
                    return trace;
                }
            }
            else if (exported.JointCount != 0 ||
                     math::Length(state.LinearVelocityWorld - releasedVelocityWorld) > P3_VELOCITY_TOLERANCE)
            {
                return trace;
            }
        }
        collision::RigidPose presentation;
        if (scene.World.TryGetInterpolatedPose(follower, 0.5, presentation) != rigid::Status::Success)
        {
            return trace;
        }
    }
    trace.IsPassing = scene.IsHealthy() == true && trace.FirstJoint.Slot == trace.SecondJoint.Slot &&
                      trace.FirstJoint != trace.SecondJoint;
    return trace;
}

bool RunAttachmentTrace() noexcept
{
    const AttachmentTrace sixty = TraceAttachment(1);
    const AttachmentTrace thirty = TraceAttachment(2);
    Evidence evidence("p3-attach-release");
    return evidence.Set("max_anchor_error_m", sixty.MaximumAnchorErrorMeters)
        .Set("release_speed_m_s", sixty.ReleasedSpeedMetersPerSecond)
        .Set("first_generation", static_cast<float64>(sixty.FirstJoint.Generation))
        .Set("second_generation", static_cast<float64>(sixty.SecondJoint.Generation))
        .Require("attach-release-twice", sixty.IsPassing == true && thirty.IsPassing == true)
        .Require("independent-anchor-distance", sixty.MaximumAnchorErrorMeters <= P3_JOINT_RESIDUAL_METERS)
        .Require("30Hz-60Hz-tick-hashes", sixty.Hashes == thirty.Hashes)
        .Finish();
}

struct LoadPathSample final
{
    float64 SupportImpulse = 0;
    float64 TopImpulse = 0;
    float64 TickSeconds = 0;
    usize Count = 0;
    bool IsExpectedPath = false;
    bool IsShortCopyMarked = false;
};

struct StackBodies final
{
    rigid::BodyHandle Support{};
    rigid::BodyHandle Bottom{};
    rigid::BodyHandle Top{};
};

StackBodies AddLoadPathStack(Scene& inoutScene, float64 horizontalWorld) noexcept
{
    constexpr float64 CUBE_MASS_KILOGRAMS = 1000;
    const collision::ShapeHandle cube = inoutScene.AddShape(collision::MakeBoxShape({CUBE_HALF, CUBE_HALF, CUBE_HALF}));
    return
    {
        .Support = inoutScene.Add(
        {
            .Motion = rigid::MotionType::Static,
            .Shape = cube,
            .Pose = { .PositionWorld = {horizontalWorld, -CUBE_HALF, 0} },
        }),
        .Bottom = inoutScene.Add(
        {
            .Shape = cube,
            .Pose = { .PositionWorld = {horizontalWorld, CUBE_HALF, 0} },
            .DensityKilogramsPerCubicMeter = CUBE_MASS_KILOGRAMS,
        }),
        .Top = inoutScene.Add(
        {
            .Shape = cube,
            .Pose = { .PositionWorld = {horizontalWorld, 1 + CUBE_HALF, 0} },
            .DensityKilogramsPerCubicMeter = CUBE_MASS_KILOGRAMS,
        }),
    };
}

bool HasContactEdge(BorrowedView<const rigid::ContactPointState> points,
                    BorrowedView<const rigid::BodyHandle> endpoints) noexcept
{
    for (const rigid::ContactPointState& point : points)
    {
        if ((point.FirstBody == endpoints[0] && point.SecondBody == endpoints[1]) ||
            (point.FirstBody == endpoints[1] && point.SecondBody == endpoints[0]))
        {
            return true;
        }
    }
    return false;
}

LoadPathSample
ReadLoadPath(const Scene& scene, const StackBodies& selected, const StackBodies& neighbor, bool hasTop) noexcept
{
    const BorrowedView<const rigid::ContactPointState> points = scene.GetContacts();
    const StaticArray<rigid::BodyHandle, 2> supportPair{selected.Support, selected.Bottom};
    const StaticArray<rigid::BodyHandle, 2> topPair{selected.Bottom, selected.Top};
    const StaticArray<rigid::BodyHandle, 3> selection{selected.Support, selected.Bottom, selected.Top};
    const StaticArray<rigid::BodyHandle, 3> other{neighbor.Support, neighbor.Bottom, neighbor.Top};
    bool hasCrossing = false;
    for (const rigid::BodyHandle selectedBody : selection)
    {
        for (const rigid::BodyHandle otherBody : other)
        {
            const StaticArray<rigid::BodyHandle, 2> pair{selectedBody, otherBody};
            hasCrossing = HasContactEdge(points, {pair.GetData(), pair.GetSize()}) == true || hasCrossing == true;
        }
    }
    const bool hasSupport = HasContactEdge(points, {supportPair.GetData(), supportPair.GetSize()});
    const bool hasUpperContact = HasContactEdge(points, {topPair.GetData(), topPair.GetSize()});
    rigid::ContactPointState shortCopy{};
    rigid::ContactExportResult shortExport;
    const bool hasShortExport = scene.World.TryExportContacts({&shortCopy, 1}, shortExport) == rigid::Status::Success;
    return
    {
        .SupportImpulse = scene.GetNormalImpulse(selected.Support, selected.Bottom),
        .TopImpulse = scene.GetNormalImpulse(selected.Bottom, selected.Top),
        .TickSeconds = shortExport.TickSeconds,
        .Count = shortExport.PointCount,
        .IsExpectedPath = hasSupport == true && hasUpperContact == hasTop && hasCrossing == false,
        .IsShortCopyMarked = hasShortExport == true && shortExport.IsComplete == false &&
                             shortExport.WrittenCount == 1 && shortExport.PointCount == points.GetSize(),
    };
}

bool RunChangedLoadPath() noexcept
{
    constexpr float64 BLOCK_WEIGHT_NEWTONS = 1000 * GRAVITY;
    constexpr float64 EXTRA_LOAD_NEWTONS = BLOCK_WEIGHT_NEWTONS * 0.5;
    constexpr float64 SETTLED_RELATIVE_ERROR = 0.015;
    constexpr float64 SEPARATION_RELATIVE_ERROR = 0.08;
    constexpr uint32 REST_TICKS = 2 * SECOND_TICKS;
    Evidence evidence("p3-load-path");
    Scene inspected;
    Scene control;
    if (inspected.Initialize({}) == false || control.Initialize({}) == false)
    {
        return evidence.Require("initialize", false).Finish();
    }
    const StackBodies selected = AddLoadPathStack(inspected, 0);
    const StackBodies neighbor = AddLoadPathStack(inspected, 4);
    const StackBodies controlSelected = AddLoadPathStack(control, 0);
    (void)AddLoadPathStack(control, 4);
    inspected.StepTicks(REST_TICKS);
    control.StepTicks(REST_TICKS, false);
    const LoadPathSample initial = ReadLoadPath(inspected, selected, neighbor, true);
    bool hasSameHashes = inspected.World.ComputeStateHash() == control.World.ComputeStateHash();
    for (uint32 tick = 0; tick < REST_TICKS; ++tick)
    {
        const Vector3d extraForceWorld{0, -EXTRA_LOAD_NEWTONS, 0};
        inspected.Push(selected.Top, extraForceWorld);
        control.Push(controlSelected.Top, extraForceWorld);
        inspected.Step();
        control.Step(false);
        hasSameHashes = hasSameHashes == true && inspected.World.ComputeStateHash() == control.World.ComputeStateHash();
    }
    const LoadPathSample loaded = ReadLoadPath(inspected, selected, neighbor, true);
    const collision::RigidPose lifted{ .PositionWorld = {0, 4, 0} };
    const bool hasLifted = inspected.World.TryTeleportBody(selected.Top, lifted) == rigid::Status::Success &&
                           control.World.TryTeleportBody(controlSelected.Top, lifted) == rigid::Status::Success;
    inspected.Step();
    control.Step(false);
    const LoadPathSample separated = ReadLoadPath(inspected, selected, neighbor, false);
    hasSameHashes = hasSameHashes == true && inspected.World.ComputeStateHash() == control.World.ComputeStateHash();
    // Use one impulse scale for all samples. A point already sums its applied impulse over all substeps.
    const float64 scale = (2 * BLOCK_WEIGHT_NEWTONS + EXTRA_LOAD_NEWTONS) * loaded.TickSeconds;
    return evidence.Set("rest_tick", REST_TICKS - 1)
        .Set("loaded_tick", 2 * REST_TICKS - 1)
        .Set("separated_tick", 2 * REST_TICKS)
        .Set("scale_n_s", scale)
        .Set("rest_support_n_s", initial.SupportImpulse)
        .Set("rest_upper_n_s", initial.TopImpulse)
        .Set("loaded_support_n_s", loaded.SupportImpulse)
        .Set("loaded_upper_n_s", loaded.TopImpulse)
        .Set("separated_support_n_s", separated.SupportImpulse)
        .Set("separated_upper_n_s", separated.TopImpulse)
        .Set("short_missing_points", static_cast<float64>(loaded.Count > 0 ? loaded.Count - 1 : 0))
        .Require("healthy", inspected.IsHealthy() == true && control.IsHealthy() == true && hasLifted == true)
        .Require("independent-edges",
                 initial.IsExpectedPath == true && loaded.IsExpectedPath == true && separated.IsExpectedPath == true)
        .Require(
            "settled-interface-loads",
            GetRelativeError(initial.SupportImpulse, 2 * BLOCK_WEIGHT_NEWTONS * initial.TickSeconds) <
                    SETTLED_RELATIVE_ERROR &&
                GetRelativeError(initial.TopImpulse, BLOCK_WEIGHT_NEWTONS * initial.TickSeconds) <
                    SETTLED_RELATIVE_ERROR &&
                GetRelativeError(loaded.SupportImpulse, scale) < SETTLED_RELATIVE_ERROR &&
                GetRelativeError(loaded.TopImpulse, (BLOCK_WEIGHT_NEWTONS + EXTRA_LOAD_NEWTONS) * loaded.TickSeconds) <
                    SETTLED_RELATIVE_ERROR)
        .Require("first-separated-tick",
                 separated.TopImpulse == 0 &&
                     GetRelativeError(separated.SupportImpulse, BLOCK_WEIGHT_NEWTONS * separated.TickSeconds) <
                         SEPARATION_RELATIVE_ERROR)
        .Require("short-copy-is-incomplete",
                 initial.IsShortCopyMarked == true && loaded.IsShortCopyMarked == true &&
                     separated.IsShortCopyMarked == true)
        .Require("snapshot-invariant-hashes", hasSameHashes == true)
        .Finish();
}
constexpr uint32 LOOP_TICKS = 4 * SECOND_TICKS;
constexpr uint32 LOOP_REVERSE_TICK = 2 * SECOND_TICKS + SECOND_TICKS / 2;
constexpr uint32 HINGE_ITERATIONS = 8;
constexpr float64 LOOP_LINK_RADIUS_METERS = 0.12;
constexpr float64 LOOP_LINK_DENSITY = 1000;
constexpr float64 LOOP_TOGGLE_DISTANCE_METERS = 0.13;
constexpr float64 LOOP_DRIVE_RADIANS_PER_SECOND = 0.84;
constexpr float64 LOOP_DRIVE_TORQUE = 24;
constexpr float64 LOOP_NEAR_TOGGLE_RADIANS = 1.52;

struct HingeEndpoints final
{
    rigid::BodyHandle First{};
    rigid::BodyHandle Second{};
    Vector3d FirstAnchor{};
    Vector3d SecondAnchor{};
};

rigid::JointDescription MakePlanarHinge(const HingeEndpoints& endpoints) noexcept
{
    const Quaternion axis = MakeAxisAngle({0, 1, 0}, -math::kHalfPi);
    return
    {
        .Kind = rigid::JointKind::Hinge,
        .FirstBody = endpoints.First,
        .SecondBody = endpoints.Second,
        .FirstFrame = { .PositionBody = endpoints.FirstAnchor, .OrientationBody = axis },
        .SecondFrame = { .PositionBody = endpoints.SecondAnchor, .OrientationBody = axis },
        .IsSecondWorld = endpoints.Second == rigid::BodyHandle{},
    };
}

Vector3d GetBodyAnchor(const rigid::BodyState& state, Vector3d anchorBody) noexcept
{
    return state.Pose.PositionWorld + RotateVector(state.Pose.OrientationWorld, anchorBody);
}

bool QueueFixtureJoint(rigid::RigidWorld& inoutWorld,
                       const rigid::JointDescription& description,
                       uint32 sequence,
                       rigid::JointHandle& outJoint) noexcept
{
    return inoutWorld.TryEnqueueCreateJoint(
               {
                   .Key = { .TargetTick = inoutWorld.GetNextTick(), .Sequence = sequence },
                   .Description = description,
               },
               outJoint) == rigid::Status::Success;
}

struct FourBarSettings final
{
    bool IsClosed = true;
    bool IsBlocked = false;
    bool IsReversed = false;
};

bool RunFourBar(const FourBarSettings& settings) noexcept
{
    constexpr float64 MAX_CLOSED_ERROR_METERS = 0.045;
    constexpr float64 MAX_BLOCKED_ERROR_METERS = 0.08;
    constexpr float64 MAX_CONTACT_PENETRATION_METERS = 0.03;
    constexpr float64 MAX_TICK_JOINT_RESIDUAL_METERS_PER_SECOND = 0.65;
    constexpr float64 MAX_CONTACT_RESIDUAL_NEWTON_SECONDS = 1;
    constexpr float64 OPEN_SEPARATION_METERS = 0.2;
    constexpr float64 MOTION_MINIMUM_METERS = 0.25;
    constexpr usize HINGE_COUNT = 4;
    Evidence evidence("p3-four-bar");
    evidence.Set("closed", settings.IsClosed == true ? 1 : 0)
        .Set("blocked", settings.IsBlocked == true ? 1 : 0)
        .Set("reverse_creation_order", settings.IsReversed == true ? 1 : 0)
        .Set("iterations", HINGE_ITERATIONS);
    Scene scene;
    if (scene.Initialize(
    {
        .SubstepCount = DOUBLE_SUBSTEPS,
        .GravityWorld = {},
        .Solver = { .IterationCount = HINGE_ITERATIONS, .RelaxIterationCount = HINGE_ITERATIONS },
        .MaxJoints = P3_JOINT_SLOTS,
    }) == false)
    {
        return evidence.Require("initialize", false).Finish();
    }
    const collision::ShapeHandle linkShape = scene.AddShape(collision::MakeSphereShape(LOOP_LINK_RADIUS_METERS));
    const rigid::BodyHandle left = scene.Add(
    {
        .Shape = linkShape,
        .Pose = { .PositionWorld = {0, 0.5, 0} },
        .DensityKilogramsPerCubicMeter = LOOP_LINK_DENSITY,
    });
    const rigid::BodyHandle cross = scene.Add(
    {
        .Shape = linkShape,
        .Pose = { .PositionWorld = {1, 1, 0} },
        .DensityKilogramsPerCubicMeter = LOOP_LINK_DENSITY,
    });
    const rigid::BodyHandle right = scene.Add(
    {
        .Shape = linkShape,
        .Pose = { .PositionWorld = {2, 0.5, 0} },
        .DensityKilogramsPerCubicMeter = LOOP_LINK_DENSITY,
    });
    if (settings.IsBlocked == true)
    {
        (void)scene.Add(
        {
            .Motion = rigid::MotionType::Static,
            .Shape = linkShape,
            .Pose = { .PositionWorld = {-0.36, 0.43, 0} },
        });
    }
    const StaticArray<HingeEndpoints, HINGE_COUNT> endpoints{
        HingeEndpoints{ .First = left, .FirstAnchor = {0, -0.5, 0} },
        HingeEndpoints{ .First = left, .Second = cross, .FirstAnchor = {0, 0.5, 0}, .SecondAnchor = {-1, 0, 0} },
        HingeEndpoints{ .First = cross, .Second = right, .FirstAnchor = {1, 0, 0}, .SecondAnchor = {0, 0.5, 0} },
        HingeEndpoints{ .First = right, .FirstAnchor = {0, -0.5, 0}, .SecondAnchor = {2, 0, 0} },
    };
    rigid::JointDescription motor = MakePlanarHinge(endpoints[0]);
    motor.Limit = { .IsEnabled = true, .Lower = -LOOP_NEAR_TOGGLE_RADIANS, .Upper = 0.12 };
    motor.Motor = { .TargetSpeed = -LOOP_DRIVE_RADIANS_PER_SECOND, .MaximumEffort = LOOP_DRIVE_TORQUE };
    const usize admitted = settings.IsClosed == true ? HINGE_COUNT : HINGE_COUNT - 1;
    rigid::JointHandle drive;
    for (usize slot = 0; slot < admitted; ++slot)
    {
        const usize index = settings.IsReversed == true ? admitted - 1 - slot : slot;
        rigid::JointHandle handle;
        if (QueueFixtureJoint(scene.World,
                              index == 0 ? motor : MakePlanarHinge(endpoints[index]),
                              static_cast<uint32>(slot),
                              handle) == false)
        {
            return evidence.Require("admit-hinge", false).Finish();
        }
        if (index == 0)
        {
            drive = handle;
        }
    }
    float64 maximumClosure = 0;
    float64 maximumOpenGap = 0;
    float64 minimumHeight = 1;
    float64 minimumHorizontalWorld = 0;
    float64 reverseHorizontalWorld = 0;
    float64 maximumPenetration = 0;
    float64 maximumJointResidual = 0;
    float64 maximumContactResidual = 0;
    float64 maximumGeometryError = 0;
    uint64 maximumStepNanoseconds = 0;
    uint32 stalledTicks = 0;
    bool hasSolidContact = false;
    bool isPassing = true;
    for (uint32 tick = 0; tick < LOOP_TICKS; ++tick)
    {
        if (tick == LOOP_REVERSE_TICK)
        {
            motor.Motor.TargetSpeed = LOOP_DRIVE_RADIANS_PER_SECOND;
            isPassing = scene.World.TryEnqueueDestroyJoint({ .Key = { .TargetTick = tick }, .Joint = drive }) ==
                            rigid::Status::Success &&
                        QueueFixtureJoint(scene.World, motor, 1, drive) == true;
        }
        const uint64 before = ludus::foundation::time::NowTicks();
        scene.Step();
        maximumStepNanoseconds = math::Max(maximumStepNanoseconds, ludus::foundation::time::NowTicks() - before);
        if (scene.IsHealthy() == false || isPassing == false)
        {
            return evidence.Set("failed_tick", tick).Require("accepted-tick", false).Finish();
        }
        StaticArray<rigid::JointState, HINGE_COUNT> joints{};
        rigid::JointExportResult exported;
        if (scene.World.TryExportJoints({joints.GetData(), joints.GetSize()}, exported) != rigid::Status::Success ||
            exported.IsComplete == false || exported.JointCount != admitted)
        {
            return evidence.Require("complete-joints", false).Finish();
        }
        for (usize index = 0; index < exported.WrittenCount; ++index)
        {
            const rigid::JointState& joint = joints[index];
            isPassing = isPassing == true && math::IsFinite(joint.AnchorFirstWorld) == true &&
                        math::IsFinite(joint.AnchorSecondWorld) == true &&
                        math::IsFinite(joint.MaximumLinearResidualMetersPerSecond) == true && joint.HasBroken == false;
            maximumJointResidual = math::Max(maximumJointResidual, joint.MaximumLinearResidualMetersPerSecond);
        }
        const rigid::BodyState leftBody = scene.GetState(left);
        const rigid::BodyState crossBody = scene.GetState(cross);
        const rigid::BodyState rightBody = scene.GetState(right);
        const Vector3d leftTopWorld = GetBodyAnchor(leftBody, endpoints[1].FirstAnchor);
        const Vector3d rightTopWorld = GetBodyAnchor(rightBody, endpoints[2].SecondAnchor);
        const StaticArray<rigid::BodyState, HINGE_COUNT> firstStates{leftBody, leftBody, crossBody, rightBody};
        const StaticArray<rigid::BodyState, HINGE_COUNT> secondStates{rigid::BodyState{},
                                                                      crossBody,
                                                                      rightBody,
                                                                      rigid::BodyState{}};
        for (usize edge = 0; edge < HINGE_COUNT; ++edge)
        {
            const HingeEndpoints& pair = endpoints[edge];
            const Vector3d firstWorld = GetBodyAnchor(firstStates[edge], pair.FirstAnchor);
            const Vector3d secondWorld = pair.Second == rigid::BodyHandle{}
                                             ? pair.SecondAnchor
                                             : GetBodyAnchor(secondStates[edge], pair.SecondAnchor);
            const float64 error = math::Length(firstWorld - secondWorld);
            if (edge < admitted)
            {
                maximumClosure = math::Max(maximumClosure, error);
            }
            else
            {
                maximumOpenGap = math::Max(maximumOpenGap, error);
            }
        }
        // Independently check the four-bar's side radii, cross-link length and planar branch.
        const Vector3d crossSpanWorld = rightTopWorld - leftTopWorld;
        const float64 radialError =
            math::Max(math::Abs(math::Length(leftTopWorld) - 1),
                      math::Abs(math::Length(rightTopWorld - endpoints[HINGE_COUNT - 1].SecondAnchor) - 1));
        if (settings.IsClosed == true)
        {
            maximumGeometryError =
                math::Max(maximumGeometryError,
                          math::Max(radialError,
                                    math::Max(math::Abs(math::Length(crossSpanWorld) - 2),
                                              math::Max(math::Abs(leftTopWorld.Z), math::Abs(rightTopWorld.Z)))));
        }
        minimumHeight = math::Min(minimumHeight, leftTopWorld.Y);
        minimumHorizontalWorld = math::Min(minimumHorizontalWorld, leftTopWorld.X);
        reverseHorizontalWorld = leftTopWorld.X;
        if (tick < LOOP_REVERSE_TICK && math::Length(leftBody.AngularVelocityWorld) < 0.03)
        {
            ++stalledTicks;
        }
        hasSolidContact = hasSolidContact == true || scene.GetContacts().GetSize() > 0;
        maximumPenetration = math::Max(maximumPenetration, scene.GetMaxPenetration());
        maximumContactResidual =
            math::Max(maximumContactResidual, scene.World.GetSolverDiagnostics().MaxNormalResidualNewtonSeconds);
    }
    return evidence.Set("max_closure_m", maximumClosure)
        .Set("unconstrained_end_gap_m", maximumOpenGap)
        .Set("planar_length_error_m", maximumGeometryError)
        .Set("lowest_pivot_m", minimumHeight)
        .Set("stalled_ticks", stalledTicks)
        .Set("penetration_m", maximumPenetration)
        .Set("joint_residual_m_s", maximumJointResidual)
        .Set("normal_residual_n_s", maximumContactResidual)
        .Set("max_step_ns", static_cast<float64>(maximumStepNanoseconds))
        .Require("finite-ticks", isPassing == true && scene.IsHealthy() == true)
        .Require("closure-within-cap",
                 maximumClosure <= (settings.IsBlocked == true ? MAX_BLOCKED_ERROR_METERS : MAX_CLOSED_ERROR_METERS))
        .Require("bounded-residual",
                 maximumJointResidual < MAX_TICK_JOINT_RESIDUAL_METERS_PER_SECOND &&
                     maximumContactResidual < MAX_CONTACT_RESIDUAL_NEWTON_SECONDS)
        .Require("moved-and-reversed",
                 minimumHorizontalWorld < -MOTION_MINIMUM_METERS &&
                     reverseHorizontalWorld > minimumHorizontalWorld + MOTION_MINIMUM_METERS)
        .Require("planar-lengths", maximumGeometryError <= 2 * MAX_BLOCKED_ERROR_METERS)
        .Require("open-or-toggle",
                 settings.IsClosed == false
                     ? maximumOpenGap > OPEN_SEPARATION_METERS
                     : (settings.IsBlocked == true || minimumHeight < LOOP_TOGGLE_DISTANCE_METERS))
        .Require("obstacle",
                 settings.IsBlocked == hasSolidContact && maximumPenetration <= MAX_CONTACT_PENETRATION_METERS)
        .Finish();
}
constexpr uint32 OSCILLATION_SECONDS = 5;
constexpr uint32 CONVERGENCE_STEPS_PER_TICK = 4;
constexpr uint32 MAX_OSCILLATION_TICKS = OSCILLATION_SECONDS * SECOND_TICKS * CONVERGENCE_STEPS_PER_TICK;

struct HingeOscillation final
{
    float64 MaximumAnchorErrorMeters = 0;
    float64 MaximumRowResidualMetersPerSecond = 0;
    float64 InitialEnergyJoules = 0;
    float64 PeakEnergyJoules = 0;
    float64 FinalEnergyJoules = 0;
    float64 PeriodSeconds = 0;
    float64 StepP95Microseconds = 0;
    uint64 LastHash = 0;
    bool IsPassing = false;
};

struct OscillationSolverSettings final
{
    uint32 IterationCount = HINGE_ITERATIONS;
    float64 Hertz = rigid::DEFAULT_JOINT_HERTZ;
    float64 DampingRatio = 1;
};

HingeOscillation
TraceHingeOscillation(uint32 stepsPerTick, float64 loadRatio, const OscillationSolverSettings& solver) noexcept
{
    constexpr float64 INITIAL_ANGLE = 0.3;
    constexpr float64 LINK_DENSITY = 1000;
    constexpr float64 OSCILLATION_RADIUS_METERS = 0.15;
    constexpr uint32 P95_PERCENT = 95;
    constexpr uint32 FULL_PERCENT = 100;
    HingeOscillation result;
    const float64 seconds = TICK / static_cast<float64>(stepsPerTick);
    const usize count = OSCILLATION_SECONDS * SECOND_TICKS * stepsPerTick;
    Scene scene;
    if (scene.Initialize(
    {
        .SubstepCount = DOUBLE_SUBSTEPS,
        .Solver = { .IterationCount = solver.IterationCount, .RelaxIterationCount = solver.IterationCount },
        .MaxJoints = P3_JOINT_SLOTS,
        .TickSeconds = seconds,
    }) == false)
    {
        return result;
    }
    const collision::ShapeHandle sphere = scene.AddShape(collision::MakeSphereShape(OSCILLATION_RADIUS_METERS));
    const Quaternion rotation = MakeAxisAngle({0, 0, 1}, INITIAL_ANGLE);
    const rigid::BodyHandle link = scene.Add(
    {
        .Shape = sphere,
        .Pose = { .PositionWorld = RotateVector(rotation, {0, -0.5, 0}), .OrientationWorld = rotation },
        .DensityKilogramsPerCubicMeter = LINK_DENSITY,
    });
    rigid::JointHandle pivot;
    rigid::JointDescription pivotDescription = MakePlanarHinge({ .First = link, .FirstAnchor = {0, 0.5, 0} });
    pivotDescription.Hertz = solver.Hertz;
    pivotDescription.DampingRatio = solver.DampingRatio;
    if (QueueFixtureJoint(scene.World, pivotDescription, 0, pivot) == false)
    {
        return result;
    }
    const bool hasLoad = loadRatio > 0;
    rigid::BodyHandle load;
    if (hasLoad == true)
    {
        constexpr float64 LOAD_CENTER_METERS = 1.5;
        load = scene.Add(
        {
            .Shape = sphere,
            .Pose =
            {
                .PositionWorld = RotateVector(rotation, {0, -LOAD_CENTER_METERS, 0}),
                .OrientationWorld = rotation,
            },
            .DensityKilogramsPerCubicMeter = LINK_DENSITY * loadRatio,
        });
        rigid::JointHandle loadJoint;
        rigid::JointDescription loadDescription = MakePlanarHinge(
        {
            .First = link,
            .Second = load,
            .FirstAnchor = {0, -0.5, 0},
            .SecondAnchor = {0, 0.5, 0},
        });
        loadDescription.Hertz = solver.Hertz;
        loadDescription.DampingRatio = solver.DampingRatio;
        if (QueueFixtureJoint(scene.World, loadDescription, 1, loadJoint) == false)
        {
            return result;
        }
    }
    rigid::BodyMassInfo firstMass;
    rigid::BodyMassInfo secondMass;
    if (scene.World.TryGetBodyMass(link, firstMass) != rigid::Status::Success ||
        (hasLoad == true && scene.World.TryGetBodyMass(load, secondMass) != rigid::Status::Success))
    {
        return result;
    }
    const auto getEnergy = [&]() noexcept {
        constexpr float64 LOAD_REST_HEIGHT_OFFSET_METERS = 1.5;
        const float64 linkHeight = scene.GetState(link).Pose.PositionWorld.Y + 0.5;
        float64 energy = ComputeKineticEnergy(scene, link) + firstMass.Frame.MassKilograms * GRAVITY * linkHeight;
        if (hasLoad == true)
        {
            const float64 loadHeight = scene.GetState(load).Pose.PositionWorld.Y + LOAD_REST_HEIGHT_OFFSET_METERS;
            energy += ComputeKineticEnergy(scene, load) + secondMass.Frame.MassKilograms * GRAVITY * loadHeight;
        }
        return energy;
    };
    StaticArray<uint64, MAX_OSCILLATION_TICKS> elapsed{};
    result.InitialEnergyJoules = getEnergy();
    result.PeakEnergyJoules = result.InitialEnergyJoules;
    float64 previousHorizontalWorld = scene.GetState(link).Pose.PositionWorld.X;
    float64 firstCrossingSeconds = 0;
    for (usize tick = 0; tick < count; ++tick)
    {
        const uint64 start = ludus::foundation::time::NowTicks();
        scene.Step(false);
        elapsed[tick] = ludus::foundation::time::NowTicks() - start;
        StaticArray<rigid::JointState, 2> joints{};
        rigid::JointExportResult exported;
        if (scene.IsHealthy() == false ||
            scene.World.TryExportJoints({joints.GetData(), joints.GetSize()}, exported) != rigid::Status::Success ||
            exported.IsComplete == false || exported.JointCount != (hasLoad == true ? 2U : 1U))
        {
            return result;
        }
        for (usize index = 0; index < exported.WrittenCount; ++index)
        {
            result.MaximumRowResidualMetersPerSecond =
                math::Max(result.MaximumRowResidualMetersPerSecond, joints[index].MaximumLinearResidualMetersPerSecond);
        }
        const rigid::BodyState linkState = scene.GetState(link);
        const float64 worldPivotError = math::Length(GetBodyAnchor(linkState, {0, 0.5, 0}));
        result.MaximumAnchorErrorMeters = math::Max(result.MaximumAnchorErrorMeters, worldPivotError);
        if (hasLoad == true)
        {
            const Vector3d linkAnchorWorld = GetBodyAnchor(linkState, {0, -0.5, 0});
            const Vector3d loadAnchorWorld = GetBodyAnchor(scene.GetState(load), {0, 0.5, 0});
            result.MaximumAnchorErrorMeters =
                math::Max(result.MaximumAnchorErrorMeters, math::Length(linkAnchorWorld - loadAnchorWorld));
        }
        result.FinalEnergyJoules = getEnergy();
        result.PeakEnergyJoules = math::Max(result.PeakEnergyJoules, result.FinalEnergyJoules);
        const float64 horizontalWorld = linkState.Pose.PositionWorld.X;
        if (previousHorizontalWorld > 0 && horizontalWorld <= 0 && result.PeriodSeconds == 0)
        {
            const float64 fraction = previousHorizontalWorld / (previousHorizontalWorld - horizontalWorld);
            const float64 crossingSeconds = (static_cast<float64>(tick) + fraction) * seconds;
            if (firstCrossingSeconds == 0)
            {
                firstCrossingSeconds = crossingSeconds;
            }
            else
            {
                result.PeriodSeconds = crossingSeconds - firstCrossingSeconds;
            }
        }
        previousHorizontalWorld = horizontalWorld;
    }
    ludus::foundation::Sort(elapsed.GetData(), count, [](uint64 left, uint64 right) noexcept { return left < right; });
    const usize p95 = (count * P95_PERCENT + FULL_PERCENT - 1) / FULL_PERCENT - 1;
    result.StepP95Microseconds =
        static_cast<float64>(elapsed[p95]) / static_cast<float64>(ludus::foundation::time::NANOSECONDS_PER_MICROSECOND);
    result.LastHash = scene.World.ComputeStateHash();
    result.IsPassing = scene.IsHealthy() == true && result.PeriodSeconds > 0 &&
                       math::IsFinite(result.FinalEnergyJoules) == true &&
                       math::IsFinite(result.PeakEnergyJoules) == true;
    return result;
}

bool RunHingeStability() noexcept
{
    constexpr float64 MAX_ANCHOR_DRIFT_METERS = 0.025;
    constexpr float64 MAX_PEAK_ENERGY_GAIN = 0.08;
    constexpr float64 MAX_REFERENCE_PERIOD_ERROR = 0.12;
    constexpr float64 MAX_EXTRA_DECAY_FRACTION = 0.25;
    constexpr StaticArray<float64, 3> MASS_RATIOS{0, 10, 40};
    bool isPassing = true;
    for (const float64 massRatio : MASS_RATIOS)
    {
        constexpr float64 MAXIMUM_ADAPTIVE_DAMPING = 2;
        constexpr float64 ADAPTATION_MASS_RATIO = 10;
        constexpr OscillationSolverSettings HEAVY_SOLVER
        {
            .IterationCount = 2 * HINGE_ITERATIONS,
            .Hertz = 2 * rigid::DEFAULT_JOINT_HERTZ,
        };
        const float64 adaptiveDamping =
            math::Clamp(math::Sqrt(massRatio / ADAPTATION_MASS_RATIO), 1.0, MAXIMUM_ADAPTIVE_DAMPING);
        const HingeOscillation baselineReference = TraceHingeOscillation(CONVERGENCE_STEPS_PER_TICK, massRatio, {});
        for (const uint32 stepsPerTick : {1U, 2U})
        {
            const HingeOscillation baseline = TraceHingeOscillation(stepsPerTick, massRatio, {});
            const bool shouldCompareDamping =
                baseline.MaximumAnchorErrorMeters >= MAX_ANCHOR_DRIFT_METERS ||
                baseline.PeakEnergyJoules > baseline.InitialEnergyJoules * (1 + MAX_PEAK_ENERGY_GAIN);
            const HingeOscillation adaptive =
                shouldCompareDamping == true
                    ? TraceHingeOscillation(stepsPerTick, massRatio, { .DampingRatio = adaptiveDamping })
                    : baseline;
            // Record the equal-work damping comparison. Qualify additional work and stiffness separately.
            const OscillationSolverSettings solver =
                shouldCompareDamping == true ? HEAVY_SOLVER : OscillationSolverSettings{};
            const HingeOscillation sample =
                shouldCompareDamping == true ? TraceHingeOscillation(stepsPerTick, massRatio, solver) : baseline;
            const HingeOscillation reference =
                shouldCompareDamping == true ? TraceHingeOscillation(CONVERGENCE_STEPS_PER_TICK, massRatio, solver)
                                             : baselineReference;
            const HingeOscillation replay = TraceHingeOscillation(stepsPerTick, massRatio, solver);
            const float64 decay = 1 - sample.FinalEnergyJoules / sample.InitialEnergyJoules;
            const float64 referenceDecay = 1 - reference.FinalEnergyJoules / reference.InitialEnergyJoules;
            Evidence evidence("p3-hinge-stability");
            const bool isCasePassing =
                evidence.Set("mass_ratio", massRatio)
                    .Set("tick_s", TICK / static_cast<float64>(stepsPerTick))
                    .Set("reference_tick_s", TICK / CONVERGENCE_STEPS_PER_TICK)
                    .Set("iterations", solver.IterationCount)
                    .Set("frequency_hz", solver.Hertz)
                    .Set("comparison_iterations", HINGE_ITERATIONS)
                    .Set("max_anchor_error_m", sample.MaximumAnchorErrorMeters)
                    .Set("max_row_residual_m_s", sample.MaximumRowResidualMetersPerSecond)
                    .Set("baseline_anchor_error_m", baseline.MaximumAnchorErrorMeters)
                    .Set("baseline_decay", 1 - baseline.FinalEnergyJoules / baseline.InitialEnergyJoules)
                    .Set("comparison_damping_ratio", shouldCompareDamping == true ? adaptiveDamping : 1)
                    .Set("adaptive_anchor_error_m", adaptive.MaximumAnchorErrorMeters)
                    .Set("adaptive_decay", 1 - adaptive.FinalEnergyJoules / adaptive.InitialEnergyJoules)
                    .Set("initial_j", sample.InitialEnergyJoules)
                    .Set("peak_j", sample.PeakEnergyJoules)
                    .Set("settled_j", sample.FinalEnergyJoules)
                    .Set("period_s", sample.PeriodSeconds)
                    .Set("reference_period_s", reference.PeriodSeconds)
                    .Set("energy_decay", decay)
                    .Set("reference_decay", referenceDecay)
                    .Set("step_p95_us", sample.StepP95Microseconds)
                    .Require("finite-oscillation", sample.IsPassing == true && reference.IsPassing == true)
                    .Require("anchor-drift", sample.MaximumAnchorErrorMeters < MAX_ANCHOR_DRIFT_METERS)
                    .Require("bounded-peak-energy",
                             sample.PeakEnergyJoules < sample.InitialEnergyJoules * (1 + MAX_PEAK_ENERGY_GAIN))
                    .Require("period-convergence",
                             GetRelativeError(sample.PeriodSeconds, reference.PeriodSeconds) <
                                 MAX_REFERENCE_PERIOD_ERROR)
                    .Require("bounded-energy-decay", math::Abs(decay - referenceDecay) < MAX_EXTRA_DECAY_FRACTION)
                    .Require("deterministic-replay", replay.IsPassing == true && sample.LastHash == replay.LastHash)
                    .Finish();
            isPassing = isCasePassing == true && isPassing == true;
        }
    }
    return isPassing;
}

constexpr uint32 GRAPH_TICKS = 6;
constexpr uint32 GRAPH_JOIN_TICK = 1;
constexpr uint32 GRAPH_GAP_TICK = 3;
constexpr uint32 GRAPH_SPLIT_TICK = 4;
constexpr usize GRAPH_BODY_COUNT = 4;
constexpr usize GRAPH_EDGE_COUNT = 3;
constexpr uint32 LEFT_GROUP_EDGE = 1U << 0U;
constexpr uint32 RIGHT_GROUP_EDGE = 1U << 1U;
constexpr uint32 BRIDGE_EDGE = 1U << 2U;
constexpr uint32 GROUP_EDGES = LEFT_GROUP_EDGE | RIGHT_GROUP_EDGE;

struct GraphTick final
{
    uint64 Hash = 0;
    uint32 Edges = 0;
    uint32 Components = 0;
    bool IsComplete = false;

    bool operator==(const GraphTick&) const noexcept = default;
};

using GraphTicks = StaticArray<GraphTick, GRAPH_TICKS>;
using GraphBodies = StaticArray<rigid::BodyHandle, GRAPH_BODY_COUNT>;

uint32 CountGraphComponents(const GraphBodies& bodies,
                            const StaticArray<rigid::JointState, GRAPH_EDGE_COUNT>& joints,
                            usize count) noexcept
{
    StaticArray<usize, GRAPH_BODY_COUNT> labels{0, 1, 2, 3};
    for (usize index = 0; index < count; ++index)
    {
        const rigid::JointState& joint = joints[index];
        usize first = GRAPH_BODY_COUNT;
        usize second = GRAPH_BODY_COUNT;
        for (usize member = 0; member < bodies.GetSize(); ++member)
        {
            first = bodies[member] == joint.FirstBody ? member : first;
            second = bodies[member] == joint.SecondBody ? member : second;
        }
        if (first == GRAPH_BODY_COUNT || second == GRAPH_BODY_COUNT)
        {
            return 0;
        }
        const usize removed = labels[second];
        for (usize& label : labels)
        {
            label = label == removed ? labels[first] : label;
        }
    }
    uint32 components = 0;
    for (usize member = 0; member < labels.GetSize(); ++member)
    {
        if (labels[member] == member)
        {
            ++components;
        }
    }
    return components;
}

bool TraceGraph(uint32 ticksPerFrame, GraphTicks& outTicks, uint64& outReopenNanoseconds) noexcept
{
    Scene scene;
    if (scene.Initialize({ .GravityWorld = {}, .MaxJoints = P3_JOINT_SLOTS }) == false)
    {
        return false;
    }
    rigid::RigidWorldCheckpoint splitCheckpoint;
    if (splitCheckpoint.TryReserve(scene.World) != rigid::Status::Success)
    {
        return false;
    }
    const collision::ShapeHandle sphere = scene.AddShape(collision::MakeSphereShape(0.2));
    const GraphBodies bodies{
        scene.Add({ .Shape = sphere }),
        scene.Add({ .Shape = sphere, .Pose = { .PositionWorld = {1, 0, 0} } }),
        scene.Add({ .Shape = sphere, .Pose = { .PositionWorld = {3, 0, 0} } }),
        scene.Add({ .Shape = sphere, .Pose = { .PositionWorld = {4, 0, 0} } }),
    };
    rigid::JointHandle left;
    rigid::JointHandle right;
    rigid::JointHandle bridge;
    if (QueueFixtureJoint(scene.World,
                          { .FirstBody = bodies[0], .SecondBody = bodies[1], .DistanceMeters = 1 },
                          0,
                          left) == false ||
        QueueFixtureJoint(scene.World,
                          { .FirstBody = bodies[2], .SecondBody = bodies[3], .DistanceMeters = 1 },
                          1,
                          right) == false)
    {
        return false;
    }
    while (scene.World.GetNextTick() < GRAPH_TICKS)
    {
        for (uint32 step = 0; step < ticksPerFrame && scene.World.GetNextTick() < GRAPH_TICKS; ++step)
        {
            const uint64 tick = scene.World.GetNextTick();
            if (tick == GRAPH_JOIN_TICK &&
                QueueFixtureJoint(scene.World,
                                  { .FirstBody = bodies[1], .SecondBody = bodies[2], .DistanceMeters = 2 },
                                  0,
                                  bridge) == false)
            {
                return false;
            }
            if (tick == GRAPH_SPLIT_TICK &&
                scene.World.TryEnqueueDestroyJoint({ .Key = { .TargetTick = tick }, .Joint = bridge }) !=
                    rigid::Status::Success)
            {
                return false;
            }
            // Single-step reader. The offline table deliberately omits one accepted snapshot.
            scene.Step();
            GraphTick& record = outTicks[tick];
            if (tick == GRAPH_SPLIT_TICK && splitCheckpoint.TryCapture(scene.World) != rigid::Status::Success)
            {
                return false;
            }
            record.Hash = scene.World.ComputeStateHash();
            if (tick == GRAPH_GAP_TICK)
            {
                continue;
            }
            StaticArray<rigid::JointState, GRAPH_EDGE_COUNT> joints{};
            rigid::JointExportResult exported;
            if (scene.World.TryExportJoints({joints.GetData(), joints.GetSize()}, exported) != rigid::Status::Success ||
                exported.IsComplete == false || exported.Tick != tick || scene.GetContacts().GetSize() != 0)
            {
                return false;
            }
            record.IsComplete = true;
            record.Components = CountGraphComponents(bodies, joints, exported.WrittenCount);
            for (usize index = 0; index < exported.WrittenCount; ++index)
            {
                const rigid::JointState& joint = joints[index];
                if (joint.Joint == left && joint.FirstBody == bodies[0] && joint.SecondBody == bodies[1])
                {
                    record.Edges |= LEFT_GROUP_EDGE;
                }
                else if (joint.Joint == right && joint.FirstBody == bodies[2] && joint.SecondBody == bodies[3])
                {
                    record.Edges |= RIGHT_GROUP_EDGE;
                }
                else if (joint.Joint == bridge && joint.FirstBody == bodies[1] && joint.SecondBody == bodies[2])
                {
                    record.Edges |= BRIDGE_EDGE;
                }
                else
                {
                    return false;
                }
            }
        }
        collision::RigidPose presentation;
        if (scene.World.TryGetInterpolatedPose(bodies[0], 0.5, presentation) != rigid::Status::Success)
        {
            return false;
        }
    }
    const uint64 begin = ludus::foundation::time::NowTicks();
    if (splitCheckpoint.TryRestore(scene.World) != rigid::Status::Success)
    {
        return false;
    }
    StaticArray<rigid::JointState, GRAPH_EDGE_COUNT> reopened{};
    rigid::JointExportResult exportResult;
    const bool hasReopened =
        scene.World.TryExportJoints({reopened.GetData(), reopened.GetSize()}, exportResult) == rigid::Status::Success &&
        exportResult.IsComplete == true && exportResult.Tick == GRAPH_SPLIT_TICK;
    outReopenNanoseconds = ludus::foundation::time::NowTicks() - begin;
    return scene.IsHealthy() == true && hasReopened == true &&
           scene.World.ComputeStateHash() == outTicks[GRAPH_SPLIT_TICK].Hash &&
           CountGraphComponents(bodies, reopened, exportResult.WrittenCount) == 2;
}

bool RunTransientGraph() noexcept
{
    GraphTicks sixty{};
    GraphTicks thirty{};
    uint64 reopenSixtyNanoseconds = 0;
    uint64 reopenThirtyNanoseconds = 0;
    const bool hasTraces =
        TraceGraph(1, sixty, reopenSixtyNanoseconds) == true && TraceGraph(2, thirty, reopenThirtyNanoseconds) == true;
    bool hasExpectedEdges = true;
    bool hasExpectedComponents = true;
    const StaticArray<const char*, GRAPH_TICKS> tickNames{"before", "join", "same", "gap", "split", "after"};
    Evidence evidence("p3-transient-connections");
    for (usize tick = 0; tick < sixty.GetSize(); ++tick)
    {
        const GraphTick& sample = sixty[tick];
        if (tick == GRAPH_GAP_TICK)
        {
            evidence.Set(tickNames[tick], "unknown");
            hasExpectedEdges = sample.IsComplete == false && hasExpectedEdges == true;
            continue;
        }
        const bool hasBridge = tick >= GRAPH_JOIN_TICK && tick < GRAPH_SPLIT_TICK;
        const uint32 expected = hasBridge == true ? GROUP_EDGES | BRIDGE_EDGE : GROUP_EDGES;
        evidence.Set(tickNames[tick], static_cast<float64>(sample.Edges));
        hasExpectedEdges = sample.IsComplete == true && sample.Edges == expected && hasExpectedEdges == true;
        hasExpectedComponents = sample.Components == (hasBridge == true ? 1U : 2U) && hasExpectedComponents == true;
    }
    return evidence.Set("left_0_to_1", LEFT_GROUP_EDGE)
        .Set("right_2_to_3", RIGHT_GROUP_EDGE)
        .Set("bridge_1_to_2", BRIDGE_EDGE)
        .Set("first_proven_split_tick", GRAPH_SPLIT_TICK)
        .Set("max_reopen_ns", static_cast<float64>(math::Max(reopenSixtyNanoseconds, reopenThirtyNanoseconds)))
        .Require("stable-edges-and-missing-snapshot", hasExpectedEdges == true)
        .Require("components-from-enumerated-edges", hasExpectedComponents == true)
        .Require("30Hz-60Hz-replay", hasTraces == true && sixty == thirty)
        .Finish();
}
} // namespace

bool ExerciseInstalledRigidP3() noexcept
{
    const bool isAttachmentPassing = RunAttachmentTrace();
    const bool isLoadPathPassing = RunChangedLoadPath();
    const bool isGraphPassing = RunTransientGraph();
    bool isPassing = isAttachmentPassing == true && isLoadPathPassing == true && isGraphPassing == true;
    isPassing = RunHingeStability() == true && isPassing == true;
    for (const FourBarSettings& settings : {FourBarSettings{ .IsClosed = false },
                                            FourBarSettings{},
                                            FourBarSettings{ .IsBlocked = true },
                                            FourBarSettings{ .IsReversed = true }})
    {
        isPassing = RunFourBar(settings) == true && isPassing == true;
    }
    return isPassing;
}
