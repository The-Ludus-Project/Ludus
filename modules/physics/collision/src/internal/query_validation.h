#pragma once

// Raycast validation shared by TriangleMesh and CollisionWorld, so world queries fail exactly as mesh queries do.

#include <ludus/foundation/base/core.h>

#include <ludus/physics/collision/collision_world.h>
#include <ludus/physics/collision/queries.h>
#include <ludus/physics/collision/status.h>

namespace ludus::physics::collision
{
class TriangleMesh;
}

namespace ludus::physics::collision::internal
{
/// Validate a collider pose: finite, a unit orientation within UNIT_QUATERNION_SQUARED_TOLERANCE, then the
/// coordinate envelope.
[[nodiscard]] Status ValidateRigidPose(const RigidPose& pose) noexcept;

/// Validate a raycast: finiteness, then the unit direction, distance and enumerators, then the envelope.
[[nodiscard]] Status ValidateRaycast(const RaycastInput& input) noexcept;

/// The validated world ray can clip to just its endpoint in the collider's local frame.
[[nodiscard]] Status RaycastColliderMesh(const TriangleMesh& mesh,
                                         const RaycastInput& input,
                                         bool shouldStopAtFirstHit,
                                         RaycastResult& outResult) noexcept;
} // namespace ludus::physics::collision::internal
