#pragma once

#include "rigid_math.h"

#include <ludus/foundation/base/types.h>

#include <ludus/physics/rigid/rigid_world.h>

namespace ludus::physics::rigid
{
/// Serial joint rows interleaved with contact iterations. No allocation in the tick.
class RigidWorldJoints final
{
public:
    static void PrepareContactFilter(RigidWorld& inoutWorld) noexcept;
    [[nodiscard]] static bool IsContactSuppressed(const RigidWorld& world, uint32 first, uint32 second) noexcept;
    static void BeginTick(RigidWorld& inoutWorld) noexcept;
    [[nodiscard]] static CommandOutcome ApplyCommand(RigidWorld& inoutWorld,
                                                     const RigidWorld::PendingCommand& command) noexcept;
    static void PrepareSubstep(RigidWorld& inoutWorld, float64 seconds) noexcept;
    static void SolvePass(RigidWorld& inoutWorld, bool shouldUseBias) noexcept;
    static void SampleReaction(RigidWorld& inoutWorld, float64 seconds) noexcept;
    static void Publish(RigidWorld& inoutWorld, float64 seconds) noexcept;

private:
    using BodySlot = RigidWorld::BodySlot;
    using JointSlot = RigidWorld::JointSlot;
    using JointRow = RigidWorld::JointRow;
    using JointRowSide = RigidWorld::JointRowSide;

    struct Endpoint final
    {
        BodySlot* BodyOrNull = nullptr;
        internal::Rotation RotationWorld{};
        foundation::math::Vector3d AnchorWorld{};
        foundation::math::Vector3d ArmWorld{};
    };

    struct Geometry final
    {
        Endpoint First{};
        Endpoint Second{};
        internal::Matrix3x3 FirstAxesWorld{};
        foundation::math::Vector3d DeltaWorld{};
        foundation::math::Vector3d AngularErrorWorld{};
        float64 FreeCoordinate = 0;
        bool HasFreeCoordinate = true;
    };

    struct RowParameters final
    {
        foundation::math::Vector3d AxisWorld{};
        float64 Error = 0;
        float64 TargetSpeed = 0;
        float64 MaximumImpulse = 0;
        JointRowSide Side = JointRowSide::Bilateral;
        bool IsAngular = false;
        bool IsMotor = false;
        bool DoesFollowFirstFrame = false;
    };

    static void retire(RigidWorld& inoutWorld, JointSlot& inoutSlot) noexcept;
    [[nodiscard]] static bool hasAwakeEndpoint(const BodySlot* firstOrNull, const BodySlot* secondOrNull) noexcept;
    [[nodiscard]] static Endpoint resolveEndpoint(BodySlot* bodyOrNull, const BodyLocalPose& frame) noexcept;
    [[nodiscard]] static Geometry getGeometry(RigidWorld& inoutWorld, const JointDescription& description) noexcept;
    static void buildRows(JointSlot& inoutSlot, const Geometry& geometry, float64 seconds) noexcept;
    static void addRow(JointSlot& inoutSlot, const Geometry& geometry, const RowParameters& parameters) noexcept;
    [[nodiscard]] static float64 boundRowImpulse(const JointRow& row, float64 impulse) noexcept;
    static void
    applyRowImpulse(BodySlot* firstOrNull, BodySlot* secondOrNull, const JointRow& row, float64 impulse) noexcept;
    [[nodiscard]] static float64
    getRowVelocity(const BodySlot* firstOrNull, const BodySlot* secondOrNull, const JointRow& row) noexcept;
};
} // namespace ludus::physics::rigid
