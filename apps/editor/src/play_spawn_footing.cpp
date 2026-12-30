// Set Up Play's spawn check: whether the built-in player can stand at a First Person Player, and the nearest clear
// standing place when it cannot. It uses the player's own WalkingController against the World viewport's published
// Static Collider instances, so the editor and the player agree on obstruction and walkable floors.
// See docs/architecture/playable-world-workflow.md#set-up-play-for-a-project.

#include "internal/play_spawn_footing.h"

#include "internal/render_scene.h"
#include "internal/viewport_walk_collision.h"
#include "internal/world_terrain.h"

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/math/geometry.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/gameplay/traversal/walking_controller.h>

namespace ludus::editor
{
using namespace foundation;

namespace
{
using StartStatus = gameplay::traversal::WalkingController::StartStatus;

/// Spacing of the candidate grid around a blocked spawn, in metres: finer than the player's 0.48 m wide box.
constexpr float64 SEARCH_STEP_METRES = 0.25;
/// Horizontal rings searched around the spawn, out to SPAWN_FOOTING_SEARCH_RADIUS_METRES.
constexpr usize SEARCH_RING_COUNT = static_cast<usize>(SPAWN_FOOTING_SEARCH_RADIUS_METRES / SEARCH_STEP_METRES);
/// Heights searched above each horizontal candidate: up to 2 m, enough to lift a spawn out of a floor or step.
constexpr usize SEARCH_RISE_COUNT = 8;
/// Directions tried on each ring.
constexpr usize SEARCH_DIRECTION_COUNT = 16;
/// The farthest a repaired spawn may drop to its floor, in metres, so it stays beside the authored place.
constexpr float64 MAX_REPAIR_DROP_METRES = 4;

/// Clearance above the highest visible surface from which FindWalkStart drops the player, in metres.
constexpr float64 WALK_START_CLEARANCE_METRES = 1;

/// The visible object straight below eyeWorld, when it is not already a Static Collider; empty otherwise.
QString FindFloorObject(const RenderScene& scene, math::Vector3d eyeWorld)
{
    const math::Ray3 downWorld{
        {static_cast<float32>(eyeWorld.X), static_cast<float32>(eyeWorld.Y), static_cast<float32>(eyeWorld.Z)},
        {0, -1, 0}};
    float64 distance = 0;
    usize objectIndex = 0;
    if (TryTraceRenderSceneRay(scene, downWorld, distance, &objectIndex) == false)
    {
        return {};
    }
    const QString& id = scene.Objects[static_cast<qsizetype>(objectIndex)].Id;
    return scene.StaticColliderEntityIds.contains(id) == true || IsTerrainWaterObjectId(id) == true ? QString() : id;
}

/// Whether the player at candidateEyeWorld is clear and lands on a floor close below; outEyeWorld then stands on it.
bool TryStandAt(gameplay::traversal::WalkingController& inoutWalk,
                math::Vector3d candidateEyeWorld,
                math::Vector3d& outEyeWorld) noexcept
{
    float64 drop = 0;
    if (inoutWalk.Place(candidateEyeWorld) != StartStatus::Ready || inoutWalk.FindFloorBelow(drop) == false ||
        drop > MAX_REPAIR_DROP_METRES)
    {
        return false;
    }
    outEyeWorld = {candidateEyeWorld.X, candidateEyeWorld.Y - drop, candidateEyeWorld.Z};
    return true;
}

/// Search rings of growing radius around eyeWorld, each from the spawn's height upward, for the clear standing place
/// nearest to the authored eye. Distance includes the drop to the floor, so a place through a thin wall onto lower
/// ground loses to an equally close one on the spawn's own floor. A ring wider than the best distance cannot hold a
/// nearer place, which ends the search.
bool FindClearEye(gameplay::traversal::WalkingController& inoutWalk,
                  math::Vector3d eyeWorld,
                  math::Vector3d& outEyeWorld,
                  float64& outDistanceMetres) noexcept
{
    bool hasFound = false;
    float64 bestDistance = 0;
    math::Vector3d bestEyeWorld{};
    for (usize ring = 0; ring <= SEARCH_RING_COUNT; ++ring)
    {
        const float64 radius = static_cast<float64>(ring) * SEARCH_STEP_METRES;
        if (hasFound == true && radius >= bestDistance)
        {
            break;
        }
        const usize directionCount = ring == 0 ? 1 : SEARCH_DIRECTION_COUNT;
        for (usize rise = 0; rise <= SEARCH_RISE_COUNT; ++rise)
        {
            for (usize direction = 0; direction < directionCount; ++direction)
            {
                const float64 angle =
                    math::kTau * static_cast<float64>(direction) / static_cast<float64>(SEARCH_DIRECTION_COUNT);
                const math::Vector3d candidateWorld{eyeWorld.X + radius * math::Cos(angle),
                                                    eyeWorld.Y + static_cast<float64>(rise) * SEARCH_STEP_METRES,
                                                    eyeWorld.Z + radius * math::Sin(angle)};
                math::Vector3d standingWorld;
                if (TryStandAt(inoutWalk, candidateWorld, standingWorld) == false)
                {
                    continue;
                }
                const float64 distance = math::Length(standingWorld - eyeWorld);
                if (hasFound == false || distance < bestDistance)
                {
                    hasFound = true;
                    bestDistance = distance;
                    bestEyeWorld = standingWorld;
                }
            }
        }
    }
    if (hasFound == true)
    {
        outEyeWorld = bestEyeWorld;
        outDistanceMetres = bestDistance;
    }
    return hasFound;
}
} // namespace

SpawnFooting CheckSpawnFooting(const RenderScene& scene, math::Vector3d eyeWorld)
{
    SpawnFooting footing;
    gameplay::traversal::WalkingController walk;
    footing.Collision = CookWorldWalk(scene, walk);
    if (footing.Collision == StartStatus::NoGeometry)
    {
        footing.Problem = SpawnFootingProblem::NoColliders;
        footing.FloorObjectId = FindFloorObject(scene, eyeWorld);
        return footing;
    }
    if (footing.Collision != StartStatus::Ready)
    {
        footing.Problem = SpawnFootingProblem::CollisionUnavailable;
        return footing;
    }
    footing.Collision = walk.Place(eyeWorld);
    float64 drop = 0;
    switch (footing.Collision)
    {
        case StartStatus::Ready:
            if (walk.FindFloorBelow(drop) == true)
            {
                return footing;
            }
            footing.Problem = SpawnFootingProblem::NoFloor;
            footing.FloorObjectId = FindFloorObject(scene, eyeWorld);
            break;
        case StartStatus::SpawnObstructed:
            footing.Problem = SpawnFootingProblem::Obstructed;
            break;
        case StartStatus::NoGeometry:
        case StartStatus::GeometryUnavailable:
        case StartStatus::GeometryTooLarge:
        case StartStatus::GeometryOutOfRange:
        case StartStatus::SpawnOutOfRange:
        case StartStatus::InvalidDimensions:
        case StartStatus::InvalidJumpSettings:
        case StartStatus::BodyObstructed:
            footing.Problem = SpawnFootingProblem::CollisionUnavailable;
            return footing;
    }
    footing.HasClearEye = FindClearEye(walk, eyeWorld, footing.ClearEyeWorld, footing.ClearEyeDistanceMetres);
    return footing;
}
SpawnFooting FindWalkStart(const RenderScene& scene, float64 xWorld, float64 zWorld)
{
    SpawnFooting footing;
    gameplay::traversal::WalkingController walk;
    footing.Collision = CookWorldWalk(scene, walk);
    if (footing.Collision == StartStatus::NoGeometry)
    {
        footing.Problem = SpawnFootingProblem::NoColliders;
        return footing;
    }
    if (footing.Collision != StartStatus::Ready)
    {
        footing.Problem = SpawnFootingProblem::CollisionUnavailable;
        return footing;
    }
    math::Aabb3 boundsWorld;
    if (scene.TryGetBounds({}, boundsWorld) == false || math::IsFinite(xWorld) == false ||
        math::IsFinite(zWorld) == false)
    {
        footing.Problem = SpawnFootingProblem::NoFloor;
        return footing;
    }
    // Above everything, the box is clear; the fall finds the highest walkable surface under the position.
    const math::Vector3d aboveWorld{xWorld,
                                    static_cast<float64>(boundsWorld.Max.Y) + WALK_START_CLEARANCE_METRES +
                                        gameplay::traversal::WalkingBodyDimensions::DEFAULT_EYE_HEIGHT_METRES,
                                    zWorld};
    footing.Collision = walk.Place(aboveWorld);
    if (footing.Collision != StartStatus::Ready)
    {
        footing.Problem = footing.Collision == StartStatus::SpawnObstructed ? SpawnFootingProblem::Obstructed
                                                                            : SpawnFootingProblem::CollisionUnavailable;
        return footing;
    }
    float64 drop = 0;
    if (walk.FindFloorBelow(drop) == false)
    {
        footing.Problem = SpawnFootingProblem::NoFloor;
        return footing;
    }
    const math::Vector3d landingWorld{aboveWorld.X, aboveWorld.Y - drop, aboveWorld.Z};
    footing.Collision = walk.Place(landingWorld);
    if (footing.Collision == StartStatus::Ready)
    {
        footing.HasClearEye = true;
        footing.ClearEyeWorld = landingWorld;
        return footing;
    }
    footing.HasClearEye = FindClearEye(walk, landingWorld, footing.ClearEyeWorld, footing.ClearEyeDistanceMetres);
    footing.Problem = footing.HasClearEye == true ? SpawnFootingProblem::None : SpawnFootingProblem::Obstructed;
    footing.Collision = footing.HasClearEye == true ? StartStatus::Ready : footing.Collision;
    return footing;
}
} // namespace ludus::editor
