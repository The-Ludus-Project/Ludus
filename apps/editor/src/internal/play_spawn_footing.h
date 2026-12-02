#pragma once

#include <ludus/foundation/base/types.h>

#include <ludus/foundation/math/vector.hpp>

#include <ludus/gameplay/traversal/walking_controller.h>

#include <QString>

namespace ludus::editor
{
struct RenderScene;

/// How far from a blocked or unsupported spawn CheckSpawnFooting searches horizontally for a clear place, in metres.
inline constexpr foundation::float64 SPAWN_FOOTING_SEARCH_RADIUS_METRES = 3;

/// What stops a First Person Player from standing at its spawn among the World's Static Collider surfaces.
enum class SpawnFootingProblem : foundation::uint8
{
    None,
    /// The Static Collider surfaces cannot be prepared, or the spawn lies outside the collision range;
    /// SpawnFooting::Collision says which.
    CollisionUnavailable,
    /// No entity has Static Collider, so nothing holds the player up.
    NoColliders,
    /// The player's collision box overlaps a Static Collider surface.
    Obstructed,
    /// Nothing the player can stand on lies straight below the spawn, so the player would fall until the fall limit
    /// returns it to the spawn.
    NoFloor,
};

/// The outcome of CheckSpawnFooting with the repairs it found.
struct SpawnFooting final
{
    SpawnFootingProblem Problem = SpawnFootingProblem::None;
    /// The walking controller's status for the spawn; Ready when Problem is None or NoFloor.
    gameplay::traversal::WalkingController::StartStatus Collision =
        gameplay::traversal::WalkingController::StartStatus::Ready;
    /// Whether ClearEyeWorld holds a nearby eye position at which the player stands on a floor.
    bool HasClearEye = false;
    /// The eye position in world metres of the nearest clear standing place found; valid when HasClearEye is true.
    foundation::math::Vector3d ClearEyeWorld{};
    /// How far ClearEyeWorld lies from the authored eye, in metres; valid when HasClearEye is true.
    foundation::float64 ClearEyeDistanceMetres = 0;
    /// The visible object straight below the eye when it has no Static Collider (NoColliders and NoFloor only);
    /// empty otherwise. Giving it Static Collider may supply the missing floor.
    QString FloorObjectId;
};

/// Check that a First Person Player whose eye is at eyeWorld (world metres) can stand among the scene's Static
/// Collider surfaces, with the same collision box and walkable-slope rule as the built-in player. For a blocked or
/// unsupported spawn, search up to a few metres around it for a clear place standing on a floor.
/// @param scene The World's published viewport extraction; it is only read.
/// @return The problem and its repairs; Problem None when the player can start there.
[[nodiscard]] SpawnFooting CheckSpawnFooting(const RenderScene& scene, foundation::math::Vector3d eyeWorld);
} // namespace ludus::editor
