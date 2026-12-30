#include "jump_fixture.h"
#include "traversal_fixture.h"

#include <ludus/foundation/math/quaternion.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/gameplay/traversal/walking_controller.h>
#include <ludus/physics/collision/queries.h>
#include <ludus/physics/collision/triangle_mesh.h>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <limits>

using ludus::gameplay::traversal::AssistedStepContext;
using ludus::gameplay::traversal::AssistedStepResult;
using ludus::gameplay::traversal::ColliderGroupPose;
using ludus::gameplay::traversal::JumpResult;
using ludus::gameplay::traversal::StanceRequest;
using ludus::gameplay::traversal::StanceResult;
using ludus::gameplay::traversal::StaticColliderInstance;
using ludus::gameplay::traversal::WalkingDimensions;
using ludus::gameplay::traversal::WalkingInput;
using ludus::gameplay::traversal::WalkingJumpSettings;
using ludus::gameplay::traversal::WalkingStance;
using ludus::gameplay::traversal::WalkingUpdate;
namespace traversal = ludus::gameplay::traversal::fixture;
namespace jump = ludus::gameplay::traversal::jump;
namespace collision = ludus::physics::collision;
using ludus::foundation::float32;
using ludus::foundation::float64;
using ludus::foundation::uint32;
using ludus::foundation::usize;
using ludus::foundation::math::Affine3;
using ludus::foundation::math::Vector3;
using ludus::foundation::math::Vector3d;
using ludus::gameplay::traversal::WalkingController;

namespace
{
constexpr float64 FRAME_SECONDS = 1.0 / 60.0;
constexpr float64 HALF_TICK_SECONDS = 1.0 / 240.0;
constexpr float64 EYE_HEIGHT_METRES = 1.6;
constexpr float64 CONTACT_MARGIN_METRES = 0.01;
constexpr float64 TRAJECTORY_TOLERANCE_METRES = 1e-9;
constexpr Vector3d SPAWN_EYE_WORLD{0, EYE_HEIGHT_METRES, 0};
constexpr Vector3d WALK_VELOCITY_WORLD{3, 0, 0};
constexpr float64 WALL_DISTANCE_METRES = 2;
constexpr float64 BODY_RADIUS_METRES = 0.24;
constexpr usize WALK_FRAME_COUNT = 120;
constexpr Vector3 FLOOR_POSITIONS_MESH[]{{-10, 0, -10}, {-10, 0, 10}, {10, 0, -10}, {10, 0, 10}};
constexpr Vector3 WALL_POSITIONS_MESH[]{{0, 0, -5}, {0, 0, 5}, {0, 5, -5}, {0, 5, 5}};
constexpr uint32 QUAD_TRIANGLE_INDICES[]{0, 1, 2, 2, 1, 3};

StaticColliderInstance MakeFloor()
{
    return { .PositionsMesh = FLOOR_POSITIONS_MESH, .TriangleIndices = QUAD_TRIANGLE_INDICES, .MeshToWorld = {} };
}

StaticColliderInstance MakeWall()
{
    Affine3 meshToWorld;
    meshToWorld.Translation = {static_cast<float32>(WALL_DISTANCE_METRES), 0, 0};
    return
    {
        .PositionsMesh = WALL_POSITIONS_MESH,
        .TriangleIndices = QUAD_TRIANGLE_INDICES,
        .MeshToWorld = meshToWorld,
    };
}
} // namespace

TEST_CASE("First-person walking stops at an instanced wall and stays supported by the floor", "[first-person]")
{
    const StaticColliderInstance room[]{MakeFloor(), MakeWall()};
    WalkingController walk;
    REQUIRE(walk.Start(room, SPAWN_EYE_WORLD) == WalkingController::StartStatus::Ready);

    Vector3d eyeWorld;
    for (usize frame = 0; frame < WALK_FRAME_COUNT; ++frame)
    {
        eyeWorld = walk.Advance(WALK_VELOCITY_WORLD, FRAME_SECONDS, false);
    }
    const float64 contactX = WALL_DISTANCE_METRES - BODY_RADIUS_METRES;
    CHECK(eyeWorld.X == Catch::Approx(contactX).margin(CONTACT_MARGIN_METRES));
    CHECK(eyeWorld.Y == Catch::Approx(EYE_HEIGHT_METRES).margin(CONTACT_MARGIN_METRES));
    CHECK(eyeWorld.Z == 0);

    const Vector3d awayWorld = walk.Advance(-WALK_VELOCITY_WORLD, FRAME_SECONDS, false);
    CHECK(awayWorld.X < eyeWorld.X);
}

TEST_CASE("First-person walking retains a jump until the next fixed tick", "[first-person]")
{
    const StaticColliderInstance floor[]{MakeFloor()};
    WalkingController walk;
    REQUIRE(walk.Start(floor, SPAWN_EYE_WORLD) == WalkingController::StartStatus::Ready);

    CHECK(walk.Advance({}, HALF_TICK_SECONDS, true) == SPAWN_EYE_WORLD);
    CHECK(walk.Advance({}, HALF_TICK_SECONDS, false).Y > EYE_HEIGHT_METRES);
}

TEST_CASE("Rejected collision and spawn inputs preserve the accepted walk", "[first-person]")
{
    using StartStatus = WalkingController::StartStatus;
    const StaticColliderInstance room[]{MakeFloor(), MakeWall()};
    WalkingController walk;
    REQUIRE(walk.Start(room, SPAWN_EYE_WORLD) == StartStatus::Ready);
    const Vector3d acceptedEyeWorld = walk.Advance(WALK_VELOCITY_WORLD, FRAME_SECONDS, false);
    REQUIRE(acceptedEyeWorld.X > SPAWN_EYE_WORLD.X);

    const StaticColliderInstance missingPositions[]{
        { .PositionsMesh = {nullptr, 1}, .TriangleIndices = QUAD_TRIANGLE_INDICES, .MeshToWorld = {} },
    };
    const Vector3d obstructedEyeWorld{WALL_DISTANCE_METRES, EYE_HEIGHT_METRES, 0};
    CHECK(walk.Start({}, SPAWN_EYE_WORLD) == StartStatus::NoGeometry);
    CHECK(walk.Start({nullptr, 1}, SPAWN_EYE_WORLD) == StartStatus::GeometryUnavailable);
    CHECK(walk.Start(missingPositions, SPAWN_EYE_WORLD) == StartStatus::GeometryUnavailable);
    CHECK(walk.Start(room, obstructedEyeWorld) == StartStatus::SpawnObstructed);
    CHECK(walk.Advance({}, 0, false) == acceptedEyeWorld);
    CHECK(walk.Advance(WALK_VELOCITY_WORLD, FRAME_SECONDS, false).X > acceptedEyeWorld.X);
}

TEST_CASE("Static collision changes only when the accepted replacement is published", "[first-person][voxel]")
{
    using StartStatus = WalkingController::StartStatus;
    const StaticColliderInstance floor[]{MakeFloor()};
    WalkingController walk;
    REQUIRE(walk.Start(floor, SPAWN_EYE_WORLD) == StartStatus::Ready);
    constexpr Vector3d BELOW_FLOOR{0, -1, 0};
    REQUIRE(walk.StageStaticGeometry({}) == StartStatus::Ready);
    CHECK(walk.HasLineOfSight(BELOW_FLOOR) == false);
    StaticColliderInstance occupied = MakeWall();
    occupied.MeshToWorld.Translation = {};
    REQUIRE(walk.StageStaticGeometry({&occupied, 1}) == StartStatus::SpawnObstructed);
    CHECK(walk.HasLineOfSight(BELOW_FLOOR) == false);
    walk.PublishStaticGeometry();
    CHECK(walk.HasLineOfSight(BELOW_FLOOR) == true);
    CHECK(walk.Advance({}, FRAME_SECONDS, false).Y < EYE_HEIGHT_METRES);
}

TEST_CASE("One cook tests several spawns and finds the floor each one lands on", "[first-person]")
{
    constexpr float64 RAISED_METRES = 3;
    constexpr float64 OFF_FLOOR_X_METRES = 12;
    constexpr float64 UNCHANGED_DROP = -1;
    const StaticColliderInstance room[]{MakeFloor(), MakeWall()};
    WalkingController walk;
    float64 drop = UNCHANGED_DROP;
    CHECK(walk.Place(SPAWN_EYE_WORLD) == WalkingController::StartStatus::NoGeometry);
    CHECK(walk.FindFloorBelow(drop) == false);
    REQUIRE(walk.Cook(room) == WalkingController::StartStatus::Ready);

    CHECK(walk.Place({WALL_DISTANCE_METRES, EYE_HEIGHT_METRES, 0}) == WalkingController::StartStatus::SpawnObstructed);
    REQUIRE(walk.Place(SPAWN_EYE_WORLD) == WalkingController::StartStatus::Ready);
    REQUIRE(walk.FindFloorBelow(drop) == true);
    CHECK(drop == Catch::Approx(0).margin(CONTACT_MARGIN_METRES));

    REQUIRE(walk.Place({0, EYE_HEIGHT_METRES + RAISED_METRES, 0}) == WalkingController::StartStatus::Ready);
    REQUIRE(walk.FindFloorBelow(drop) == true);
    CHECK(drop == Catch::Approx(RAISED_METRES).margin(CONTACT_MARGIN_METRES));

    // Past the floor's edge nothing is below, and the drop keeps its value.
    REQUIRE(walk.Place({OFF_FLOOR_X_METRES, EYE_HEIGHT_METRES, 0}) == WalkingController::StartStatus::Ready);
    drop = UNCHANGED_DROP;
    CHECK(walk.FindFloorBelow(drop) == false);
    CHECK(drop == UNCHANGED_DROP);

    // A placed spawn walks like a started one: landing from the raised place stops on the floor.
    REQUIRE(walk.Place({0, EYE_HEIGHT_METRES + RAISED_METRES, 0}) == WalkingController::StartStatus::Ready);
    Vector3d eyeWorld;
    for (usize frame = 0; frame < WALK_FRAME_COUNT; ++frame)
    {
        eyeWorld = walk.Advance({}, FRAME_SECONDS, false);
    }
    CHECK(eyeWorld.Y == Catch::Approx(EYE_HEIGHT_METRES).margin(CONTACT_MARGIN_METRES));
}

TEST_CASE("A collider group opens without interrupting the walk and never closes on the player", "[first-person]")
{
    constexpr uint32 DOOR_GROUP = 7;
    const Vector3d behindWallWorld{WALL_DISTANCE_METRES * 2, EYE_HEIGHT_METRES, 0};
    StaticColliderInstance door = MakeWall();
    door.Group = DOOR_GROUP;
    const StaticColliderInstance instances[]{MakeFloor(), door};
    WalkingController controller;
    REQUIRE(controller.Start({instances}, SPAWN_EYE_WORLD) == WalkingController::StartStatus::Ready);
    Vector3d eyeWorld{};
    for (usize frame = 0; frame < WALK_FRAME_COUNT; ++frame)
    {
        eyeWorld = controller.Advance(WALK_VELOCITY_WORLD, FRAME_SECONDS, false);
    }
    CHECK(eyeWorld.X < WALL_DISTANCE_METRES - BODY_RADIUS_METRES + CONTACT_MARGIN_METRES);
    CHECK(controller.HasLineOfSight(behindWallWorld) == false);

    // Permanent geometry and unknown groups cannot be removed.
    CHECK(controller.SetGroupEnabled(0, false) == false);
    CHECK(controller.SetGroupEnabled(DOOR_GROUP + 1, false) == false);

    // Open in mid-jump: the jump continues from the same pose.
    eyeWorld = controller.Advance({}, FRAME_SECONDS, true);
    REQUIRE(eyeWorld.Y > EYE_HEIGHT_METRES);
    REQUIRE(controller.SetGroupEnabled(DOOR_GROUP, false) == true);
    CHECK(controller.HasLineOfSight(behindWallWorld) == true);
    const Vector3d risingWorld = controller.Advance({}, FRAME_SECONDS, false);
    CHECK(risingWorld.X == eyeWorld.X);
    CHECK(risingWorld.Y > eyeWorld.Y);

    // The doorway cannot close on a body standing in it.
    while (eyeWorld.X < WALL_DISTANCE_METRES)
    {
        eyeWorld = controller.Advance(WALK_VELOCITY_WORLD, FRAME_SECONDS, false);
    }
    CHECK(controller.SetGroupEnabled(DOOR_GROUP, true) == false);
    for (usize frame = 0; frame < WALK_FRAME_COUNT; ++frame)
    {
        eyeWorld = controller.Advance(WALK_VELOCITY_WORLD, FRAME_SECONDS, false);
    }
    CHECK(eyeWorld.X > WALL_DISTANCE_METRES + BODY_RADIUS_METRES);
    CHECK(controller.SetGroupEnabled(DOOR_GROUP, true) == true);
    CHECK(controller.HasLineOfSight({0, EYE_HEIGHT_METRES, 0}) == false);
}

TEST_CASE("Crouch retains footing and standing requires clearance", "[first-person][traversal]")
{
    const traversal::Room room;
    WalkingController walk;
    REQUIRE(room.Start(walk, traversal::TUNNEL_SPAWN_EYE_WORLD) == WalkingController::StartStatus::Ready);
    const WalkingUpdate standing = walk.Advance({}, 0);
    const WalkingUpdate crouched = walk.Advance({ .Stance = StanceRequest::Crouch }, traversal::TICK_SECONDS);
    REQUIRE(crouched.StanceChange == StanceResult::Applied);
    CHECK(crouched.Stance == WalkingStance::Crouched);
    CHECK(crouched.FeetWorld == standing.FeetWorld);
    CHECK(crouched.EyeWorld.Y ==
          Catch::Approx(traversal::TUNNEL_SPAWN_EYE_WORLD.Y - WalkingDimensions{}.Standing.EyeHeightMetres +
                        WalkingDimensions{}.Crouched.EyeHeightMetres));

    constexpr Vector3d FORWARD_WORLD{traversal::WALK_SPEED_METRES_PER_SECOND, 0, 0};
    constexpr usize FRAMES_TO_TUNNEL = 30;
    WalkingUpdate inside;
    for (usize frame = 0; frame < FRAMES_TO_TUNNEL; ++frame)
    {
        inside = walk.Advance({ .VelocityWorld = FORWARD_WORLD }, FRAME_SECONDS);
    }
    REQUIRE(inside.EyeWorld.X == Catch::Approx(-3.05));
    const WalkingUpdate denied = walk.Advance({ .Stance = StanceRequest::Stand }, traversal::TICK_SECONDS);
    CHECK(denied.StanceChange == StanceResult::InsufficientClearance);
    CHECK(denied.Stance == WalkingStance::Crouched);
    CHECK(denied.EyeWorld == inside.EyeWorld);
    CHECK(denied.FeetWorld == inside.FeetWorld);
    for (usize frame = 0; frame < FRAMES_TO_TUNNEL; ++frame)
    {
        inside = walk.Advance({ .VelocityWorld = FORWARD_WORLD }, FRAME_SECONDS);
    }
    REQUIRE(inside.EyeWorld.X > -1.75);
    const WalkingUpdate clear = walk.Advance({ .Stance = StanceRequest::Stand }, traversal::TICK_SECONDS);
    CHECK(clear.StanceChange == StanceResult::Applied);
    CHECK(clear.Stance == WalkingStance::Standing);
    CHECK(clear.FeetWorld == inside.FeetWorld);
    CHECK(clear.EyeWorld.Y > inside.EyeWorld.Y);

    for (usize frame = 0; frame < FRAMES_TO_TUNNEL; ++frame)
    {
        inside = walk.Advance({ .VelocityWorld = FORWARD_WORLD }, FRAME_SECONDS);
    }
    CHECK(inside.EyeWorld.X > static_cast<float64>(traversal::STAIR_X));
    CHECK(inside.FeetWorld.Y == Catch::Approx(traversal::APPROACH_FOOT_Y).margin(CONTACT_MARGIN_METRES));
}

TEST_CASE("An assisted press resolves once using the current target and eligibility", "[first-person][traversal]")
{
    const traversal::Room room;
    WalkingController walk;
    REQUIRE(room.Start(walk, traversal::LEDGE_APPROACH_EYE_WORLD) == WalkingController::StartStatus::Ready);
    const WalkingUpdate approach = walk.Advance({}, 0);
    const AssistedStepContext eligible = traversal::MakeContext();
    CHECK(walk.PreviewAssistedStep(eligible) == AssistedStepResult::Ready);
    CHECK(walk.Advance({}, 0).EyeWorld == approach.EyeWorld);

    WalkingInput input{ .AssistedStep = eligible, .IsAssistedStepHeld = true };
    CHECK(walk.Advance(input, HALF_TICK_SECONDS).AssistedStep == AssistedStepResult::None);
    input.AssistedStep.IsEligible = false;
    const WalkingUpdate denied = walk.Advance(input, HALF_TICK_SECONDS);
    CHECK(denied.AssistedStep == AssistedStepResult::Ineligible);
    CHECK(denied.EyeWorld == approach.EyeWorld);
    CHECK(denied.FeetWorld == approach.FeetWorld);
    input.AssistedStep.IsEligible = true;
    CHECK(walk.Advance(input, FRAME_SECONDS).AssistedStep == AssistedStepResult::None);
    input.IsAssistedStepHeld = false;
    CHECK(walk.Advance(input, HALF_TICK_SECONDS).AssistedStep == AssistedStepResult::None);
    input.IsAssistedStepHeld = true;
    const WalkingUpdate landed = walk.Advance(input, HALF_TICK_SECONDS);
    REQUIRE(landed.AssistedStep == AssistedStepResult::Completed);
    CHECK(landed.FeetWorld.X == Catch::Approx(traversal::LANDING_FEET_WORLD.X));
    CHECK(landed.FeetWorld.Y == Catch::Approx(traversal::LANDING_FEET_WORLD.Y).margin(CONTACT_MARGIN_METRES));
    CHECK(landed.FeetWorld.Z == traversal::LANDING_FEET_WORLD.Z);
    CHECK(walk.Advance(input, FRAME_SECONDS).AssistedStep == AssistedStepResult::None);

    REQUIRE(walk.Place(traversal::LEDGE_APPROACH_EYE_WORLD) == WalkingController::StartStatus::Ready);
    CHECK(walk.Advance(input, HALF_TICK_SECONDS).AssistedStep == AssistedStepResult::None);
    input.AssistedStep.LandingFeetWorld.X += 0.1;
    const WalkingUpdate changed = walk.Advance(input, HALF_TICK_SECONDS);
    CHECK(changed.AssistedStep == AssistedStepResult::Unavailable);
    CHECK(changed.EyeWorld == approach.EyeWorld);
}

TEST_CASE("Preview and assisted step reject blocked and unsupported landings", "[first-person][traversal]")
{
    using traversal::LandingLayout;
    const WalkingInput input{ .AssistedStep = traversal::MakeContext(), .IsAssistedStepHeld = true };
    WalkingController walk;
    const traversal::Room blocked(LandingLayout::Blocked);
    REQUIRE(blocked.Start(walk, traversal::LEDGE_APPROACH_EYE_WORLD) == WalkingController::StartStatus::Ready);
    CHECK(walk.PreviewAssistedStep(input.AssistedStep) == AssistedStepResult::LandingObstructed);
    const WalkingUpdate blockedStep = walk.Advance(input, traversal::TICK_SECONDS);
    CHECK(blockedStep.AssistedStep == AssistedStepResult::LandingObstructed);
    CHECK(blockedStep.EyeWorld == traversal::LEDGE_APPROACH_EYE_WORLD);

    const traversal::Room unsupported(LandingLayout::Unsupported);
    REQUIRE(unsupported.Start(walk, traversal::LEDGE_APPROACH_EYE_WORLD) == WalkingController::StartStatus::Ready);
    CHECK(walk.PreviewAssistedStep(input.AssistedStep) == AssistedStepResult::LandingObstructed);
    const WalkingUpdate unsupportedStep = walk.Advance(input, traversal::TICK_SECONDS);
    CHECK(unsupportedStep.AssistedStep == AssistedStepResult::LandingObstructed);
    CHECK(unsupportedStep.EyeWorld == traversal::LEDGE_APPROACH_EYE_WORLD);
}

TEST_CASE("An eye-visible landing fits the short body and rejects the tall body", "[first-person][traversal]")
{
    const traversal::Room room(traversal::LandingLayout::Lip);
    const WalkingDimensions tall;
    const WalkingDimensions shortBody = traversal::MakeShortDimensions();
    const Vector3d tallEyeWorld = traversal::LEDGE_APPROACH_EYE_WORLD;
    const Vector3d shortEyeWorld{tallEyeWorld.X,
                                 static_cast<float64>(traversal::APPROACH_FOOT_Y) + shortBody.Standing.EyeHeightMetres,
                                 0};
    const float64 clearance = static_cast<float64>(traversal::LIP_Y) - traversal::LANDING_FEET_WORLD.Y;
    REQUIRE(clearance - shortBody.Standing.HeightMetres > CONTACT_MARGIN_METRES);
    REQUIRE(tall.Standing.HeightMetres - clearance > CONTACT_MARGIN_METRES);

    for (const Vector3d eyeWorld : {tallEyeWorld, shortEyeWorld})
    {
        // Raycast the authored triangles independently of the controller's box sweeps.
        const Vector3d toProbeWorld = traversal::LANDING_PROBE_WORLD - eyeWorld;
        const float64 distance = ludus::foundation::math::Length(toProbeWorld);
        const collision::RaycastInput ray
        {
            .OriginMesh = eyeWorld,
            .DirectionMesh = toProbeWorld * (1 / distance),
            .MaxDistanceMeters = distance,
        };
        for (const traversal::Surface& surface : room.GetSurfaces())
        {
            collision::TriangleMesh mesh;
            REQUIRE(collision::TriangleMesh::TryCook(
                        { .PositionsMesh = surface.AsView(), .Indices = traversal::QUAD_INDICES.AsView() },
                        {},
                        mesh)
                        .Result == collision::Status::Success);
            collision::RaycastResult hit;
            REQUIRE(mesh.RaycastClosest(ray, hit) == collision::Status::Success);
            CHECK(hit.HasHit == false);
        }
    }

    const WalkingInput input{ .AssistedStep = traversal::MakeContext(), .IsAssistedStepHeld = true };
    WalkingController walk;
    REQUIRE(room.Start(walk, tallEyeWorld, tall) == WalkingController::StartStatus::Ready);
    const WalkingUpdate denied = walk.Advance(input, traversal::TICK_SECONDS);
    CHECK(denied.AssistedStep == AssistedStepResult::PathObstructed);
    CHECK(denied.EyeWorld == tallEyeWorld);
    REQUIRE(room.Start(walk, shortEyeWorld, shortBody) == WalkingController::StartStatus::Ready);
    const WalkingUpdate accepted = walk.Advance(input, traversal::TICK_SECONDS);
    CHECK(accepted.AssistedStep == AssistedStepResult::Completed);
    CHECK(accepted.FeetWorld.X == Catch::Approx(traversal::LANDING_FEET_WORLD.X));
    CHECK(accepted.FeetWorld.Y == Catch::Approx(traversal::LANDING_FEET_WORLD.Y).margin(CONTACT_MARGIN_METRES));
}

TEST_CASE("Assisted traversal is stable across presentation cadence and restart discards queued input",
          "[first-person][traversal]")
{
    const traversal::Room room;
    WalkingController walk;
    const WalkingInput input{ .AssistedStep = traversal::MakeContext(), .IsAssistedStepHeld = true };
    REQUIRE(room.Start(walk, traversal::LEDGE_APPROACH_EYE_WORLD) == WalkingController::StartStatus::Ready);
    const WalkingUpdate slow = walk.Advance(input, FRAME_SECONDS);
    REQUIRE(slow.AssistedStep == AssistedStepResult::Completed);

    REQUIRE(walk.Place(traversal::LEDGE_APPROACH_EYE_WORLD) == WalkingController::StartStatus::Ready);
    REQUIRE(walk.Advance(input, HALF_TICK_SECONDS).AssistedStep == AssistedStepResult::None);
    REQUIRE(walk.Advance(input, HALF_TICK_SECONDS).AssistedStep == AssistedStepResult::Completed);
    REQUIRE(walk.Advance(input, traversal::TICK_SECONDS).AssistedStep == AssistedStepResult::None);
    CHECK(walk.Advance({}, 0).EyeWorld == slow.EyeWorld);

    REQUIRE(walk.Place(traversal::LEDGE_APPROACH_EYE_WORLD) == WalkingController::StartStatus::Ready);
    WalkingInput queued = input;
    queued.Stance = StanceRequest::Crouch;
    REQUIRE(walk.Advance(queued, HALF_TICK_SECONDS).AssistedStep == AssistedStepResult::None);
    REQUIRE(walk.Place(traversal::LEDGE_APPROACH_EYE_WORLD) == WalkingController::StartStatus::Ready);
    const WalkingUpdate restarted = walk.Advance({ .AssistedStep = input.AssistedStep }, traversal::TICK_SECONDS);
    CHECK(restarted.AssistedStep == AssistedStepResult::None);
    CHECK(restarted.StanceChange == StanceResult::None);
    CHECK(restarted.Stance == WalkingStance::Standing);
    walk.Reset();
    CHECK(walk.Advance(input, FRAME_SECONDS).AssistedStep == AssistedStepResult::None);
    CHECK(walk.PreviewAssistedStep(input.AssistedStep) == AssistedStepResult::Unavailable);
}

TEST_CASE("Rejecting invalid dimensions preserves the accepted walk", "[first-person][traversal]")
{
    const traversal::Room room;
    WalkingController walk;
    REQUIRE(room.Start(walk, traversal::LEDGE_APPROACH_EYE_WORLD) == WalkingController::StartStatus::Ready);
    WalkingDimensions invalid;
    invalid.Crouched.HeightMetres = invalid.Standing.HeightMetres + 1;
    CHECK(room.Start(walk, traversal::TUNNEL_SPAWN_EYE_WORLD, invalid) ==
          WalkingController::StartStatus::InvalidDimensions);
    CHECK(walk.Advance({}, 0).EyeWorld == traversal::LEDGE_APPROACH_EYE_WORLD);
    CHECK(walk.PreviewAssistedStep(traversal::MakeContext()) == AssistedStepResult::Ready);
}

TEST_CASE("Jump settings outside their ranges are rejected and preserve the accepted walk", "[first-person][traversal]")
{
    const jump::Course course;
    WalkingController walk;
    REQUIRE(course.Start(walk, jump::LEVEL_START_EYE_WORLD, jump::CHARACTER_JUMP) ==
            WalkingController::StartStatus::Ready);
    constexpr float64 OVER_RANGE_FACTOR = 2;
    const WalkingJumpSettings invalid[]{
        { .TakeoffSpeedMetresPerSecond = -1 },
        { .TakeoffSpeedMetresPerSecond = WalkingJumpSettings::MAX_TAKEOFF_SPEED_METRES_PER_SECOND * OVER_RANGE_FACTOR },
        { .TakeoffSpeedMetresPerSecond = std::numeric_limits<float64>::quiet_NaN() },
        { .LedgeGraceSeconds = -jump::TICK_SECONDS },
        { .LedgeGraceSeconds = WalkingJumpSettings::MAX_LEDGE_GRACE_SECONDS * OVER_RANGE_FACTOR },
        { .LedgeGraceSeconds = std::numeric_limits<float64>::infinity() },
    };
    for (const WalkingJumpSettings& settings : invalid)
    {
        CHECK(course.Start(walk, jump::CEILING_START_EYE_WORLD, settings) ==
              WalkingController::StartStatus::InvalidJumpSettings);
        CHECK(walk.Advance({}, 0).EyeWorld == jump::LEVEL_START_EYE_WORLD);
    }
    const WalkingUpdate takeoff = walk.Advance({ .IsJumpHeld = true }, jump::TICK_SECONDS);
    CHECK(takeoff.Jump == JumpResult::TookOff);
    CHECK(takeoff.FeetWorld.Y > 0);
}

TEST_CASE("Default jump settings reproduce the built-in grounded jump", "[first-person][traversal]")
{
    const jump::Course course;
    constexpr WalkingJumpSettings BUILT_IN
    {
        .TakeoffSpeedMetresPerSecond = WalkingJumpSettings::DEFAULT_TAKEOFF_SPEED_METRES_PER_SECOND,
        .LedgeGraceSeconds = 0,
    };
    WalkingController defaults;
    WalkingController explicitSettings;
    WalkingController legacy;
    REQUIRE(course.Start(defaults, jump::LEVEL_START_EYE_WORLD, {}) == WalkingController::StartStatus::Ready);
    REQUIRE(course.Start(explicitSettings, jump::LEVEL_START_EYE_WORLD, BUILT_IN) ==
            WalkingController::StartStatus::Ready);
    REQUIRE(course.Start(legacy, jump::LEVEL_START_EYE_WORLD, {}) == WalkingController::StartStatus::Ready);
    constexpr usize REPLAY_TICKS = 150;
    float64 highestFeetY = 0;
    for (usize tick = 0; tick < REPLAY_TICKS; ++tick)
    {
        const WalkingInput input{ .IsJumpHeld = true };
        const WalkingUpdate expected = defaults.Advance(input, jump::TICK_SECONDS);
        REQUIRE(explicitSettings.Advance(input, jump::TICK_SECONDS).FeetWorld == expected.FeetWorld);
        REQUIRE(legacy.Advance({}, jump::TICK_SECONDS, tick == 0) == expected.EyeWorld);
        highestFeetY = ludus::foundation::math::Max(highestFeetY, expected.FeetWorld.Y);
    }
    CHECK(highestFeetY ==
          Catch::Approx(jump::ComputeExpectedRiseMetres(WalkingJumpSettings::DEFAULT_TAKEOFF_SPEED_METRES_PER_SECOND))
              .margin(TRAJECTORY_TOLERANCE_METRES));
}

TEST_CASE("A held jump takes off once per press and a zero takeoff speed disables jumping", "[first-person][traversal]")
{
    const jump::Course course;
    WalkingController walk;
    REQUIRE(course.Start(walk, jump::LEVEL_START_EYE_WORLD, jump::CHARACTER_JUMP) ==
            WalkingController::StartStatus::Ready);
    constexpr usize HOLD_TICKS = 360;
    usize takeoffCount = 0;
    for (usize tick = 0; tick < HOLD_TICKS; ++tick)
    {
        takeoffCount += walk.Advance({ .IsJumpHeld = true }, jump::TICK_SECONDS).Jump == JumpResult::TookOff ? 1 : 0;
    }
    CHECK(takeoffCount == 1);
    CHECK(walk.Advance({ .IsJumpHeld = true }, jump::TICK_SECONDS).IsGrounded == true);

    // A press that arrives between ticks resolves once, on the next tick.
    CHECK(walk.Advance({}, HALF_TICK_SECONDS).Jump == JumpResult::None);
    CHECK(walk.Advance({ .IsJumpHeld = true }, HALF_TICK_SECONDS).Jump == JumpResult::TookOff);
    CHECK(walk.Advance({ .IsJumpHeld = true }, jump::TICK_SECONDS).Jump == JumpResult::None);

    WalkingController grounded;
    REQUIRE(course.Start(grounded, jump::LEVEL_START_EYE_WORLD, { .TakeoffSpeedMetresPerSecond = 0 }) ==
            WalkingController::StartStatus::Ready);
    const WalkingUpdate refused = grounded.Advance({ .IsJumpHeld = true }, jump::TICK_SECONDS);
    CHECK(refused.Jump == JumpResult::Unavailable);
    CHECK(refused.IsGrounded == true);
    CHECK(refused.EyeWorld == jump::LEVEL_START_EYE_WORLD);
}

TEST_CASE("Ledge grace admits a press through its last tick and restart discards a queued press",
          "[first-person][traversal]")
{
    const jump::Course course;
    const auto pressAfterLeaving = [&course](uint32 pressTick) {
        WalkingController walk;
        REQUIRE(course.Start(walk, jump::LEDGE_START_EYE_WORLD, jump::CHARACTER_JUMP) ==
                WalkingController::StartStatus::Ready);
        const WalkingInput run{ .VelocityWorld = {jump::RUN_SPEED_METRES_PER_SECOND, 0, 0} };
        while (walk.Advance(run, jump::TICK_SECONDS).IsGrounded == true)
        {
        }
        for (uint32 tick = 1; tick < pressTick; ++tick)
        {
            REQUIRE(walk.Advance(run, jump::TICK_SECONDS).Jump == JumpResult::None);
        }
        WalkingInput press = run;
        press.ShouldJump = true;
        return walk.Advance(press, jump::TICK_SECONDS).Jump;
    };
    CHECK(pressAfterLeaving(1) == JumpResult::TookOff);
    CHECK(pressAfterLeaving(jump::LEDGE_GRACE_TICKS) == JumpResult::TookOff);
    CHECK(pressAfterLeaving(jump::LEDGE_GRACE_TICKS + 1) == JumpResult::Unavailable);

    WalkingController walk;
    REQUIRE(course.Start(walk, jump::LEVEL_START_EYE_WORLD, jump::CHARACTER_JUMP) ==
            WalkingController::StartStatus::Ready);
    CHECK(walk.Advance({ .IsJumpHeld = true }, HALF_TICK_SECONDS).Jump == JumpResult::None);
    REQUIRE(walk.Place(jump::LEVEL_START_EYE_WORLD) == WalkingController::StartStatus::Ready);
    const WalkingUpdate restarted = walk.Advance({}, jump::TICK_SECONDS);
    CHECK(restarted.Jump == JumpResult::None);
    CHECK(restarted.EyeWorld == jump::LEVEL_START_EYE_WORLD);
}

TEST_CASE("A collider group rotates around its hinge and blocks closing onto the player", "[first-person][sequence]")
{
    constexpr uint32 DOOR_GROUP = 11;
    // A thin door leaf spanning X in [2, 2.1], Z in [-0.5, 0.5], Y in [0, 2.2], hinged at (2.05, 0, -0.5).
    constexpr Vector3 LEAF_VERTICES[]{
        {2.0F, 0.0F, -0.5F},
        {2.1F, 0.0F, -0.5F},
        {2.1F, 2.2F, -0.5F},
        {2.0F, 2.2F, -0.5F},
        {2.0F, 0.0F, 0.5F},
        {2.1F, 0.0F, 0.5F},
        {2.1F, 2.2F, 0.5F},
        {2.0F, 2.2F, 0.5F},
    };
    constexpr uint32 LEAF_INDICES[]{
        0, 1, 2, 0, 2, 3, 5, 4, 7, 5, 7, 6, 4, 0, 3, 4, 3, 7, 1, 5, 6, 1, 6, 2, 3, 2, 6, 3, 6, 7,
    };
    const StaticColliderInstance instances[]{
        MakeFloor(),
        {LEAF_VERTICES, LEAF_INDICES, {}, DOOR_GROUP},
    };
    WalkingController controller;
    REQUIRE(controller.Start({instances}, SPAWN_EYE_WORLD) == WalkingController::StartStatus::Ready);

    const auto makeHingePose = [](float32 angleDegrees) {
        ludus::foundation::math::Quaternion rotation;
        REQUIRE(ludus::foundation::math::TryFromAxisAngle({0, 1, 0},
                                                          ludus::foundation::math::DegreesToRadians(angleDegrees),
                                                          rotation) == ludus::foundation::math::MathStatus::Success);
        const Vector3 pivot{2.05F, 0.0F, -0.5F};
        const Vector3 rotatedPivot = ludus::foundation::math::Rotate(rotation, pivot);
        return ColliderGroupPose
        {
            .TranslationWorld = {static_cast<float64>(pivot.X - rotatedPivot.X),
                                 static_cast<float64>(pivot.Y - rotatedPivot.Y),
                                 static_cast<float64>(pivot.Z - rotatedPivot.Z)},
            .Rotation = rotation,
        };
    };

    // Permanent geometry, unknown groups, nonfinite translations and non-unit quaternions are rejected.
    CHECK(controller.CanSetGroupPose(0, {}) == false);
    CHECK(controller.SetGroupPose(0, {}) == false);
    CHECK(controller.CanSetGroupPose(DOOR_GROUP + 1, {}) == false);
    CHECK(controller.SetGroupPose(DOOR_GROUP + 1, {}) == false);
    CHECK(controller.SetGroupPose(DOOR_GROUP,
                                  { .TranslationWorld = {std::numeric_limits<float64>::quiet_NaN(), 0, 0} }) == false);
    CHECK(controller.SetGroupPose(DOOR_GROUP, { .Rotation = {0, 2, 0, 1} }) == false);

    // Closed door blocks both line of sight and walking through the opening.
    const Vector3d acrossOpeningWorld{WALL_DISTANCE_METRES * 2, EYE_HEIGHT_METRES, 0};
    CHECK(controller.HasLineOfSight(acrossOpeningWorld) == false);
    Vector3d eyeWorld{};
    for (usize frame = 0; frame < WALK_FRAME_COUNT; ++frame)
    {
        eyeWorld = controller.Advance(WALK_VELOCITY_WORLD, FRAME_SECONDS, false);
    }
    CHECK(eyeWorld.X < 2.0 - BODY_RADIUS_METRES + CONTACT_MARGIN_METRES);

    // Swing +90 degrees around the hinge at (2.05, 0, -0.5): the leaf now lies along X in [2.05, 3.05], Z near -0.5.
    const ColliderGroupPose openPose = makeHingePose(90.0F);
    REQUIRE(controller.CanSetGroupPose(DOOR_GROUP, openPose) == true);
    REQUIRE(controller.SetGroupPose(DOOR_GROUP, openPose) == true);
    CHECK(controller.HasLineOfSight(acrossOpeningWorld) == true);

    // Walk straight through the clear opening.
    for (usize frame = 0; frame < WALK_FRAME_COUNT; ++frame)
    {
        eyeWorld = controller.Advance(WALK_VELOCITY_WORLD, FRAME_SECONDS, false);
    }
    CHECK(eyeWorld.X > 2.5);

    // The open leaf now blocks a player walking toward Z = -0.5 from (2.6, eye, 0.2).
    REQUIRE(controller.Place({2.6, EYE_HEIGHT_METRES, 0.2}) == WalkingController::StartStatus::Ready);
    CHECK(controller.HasLineOfSight({2.6, EYE_HEIGHT_METRES, -1.2}) == false);
    for (usize frame = 0; frame < WALK_FRAME_COUNT; ++frame)
    {
        eyeWorld = controller.Advance({0, 0, -3}, FRAME_SECONDS, false);
    }
    CHECK(eyeWorld.Z > -0.45 + BODY_RADIUS_METRES - CONTACT_MARGIN_METRES);

    // Place the player inside the closed doorway: closing onto the player is rejected and keeps the open pose.
    REQUIRE(controller.Place({2.05, EYE_HEIGHT_METRES, 0.0}) == WalkingController::StartStatus::Ready);
    const ColliderGroupPose closedPose{};
    CHECK(controller.CanSetGroupPose(DOOR_GROUP, closedPose) == false);
    CHECK(controller.SetGroupPose(DOOR_GROUP, closedPose) == false);
    CHECK(controller.HasLineOfSight(acrossOpeningWorld) == true);

    // Once the player steps clear, closing succeeds and blocks the doorway again.
    REQUIRE(controller.Place(SPAWN_EYE_WORLD) == WalkingController::StartStatus::Ready);
    REQUIRE(controller.CanSetGroupPose(DOOR_GROUP, closedPose) == true);
    REQUIRE(controller.SetGroupPose(DOOR_GROUP, closedPose) == true);
    CHECK(controller.HasLineOfSight(acrossOpeningWorld) == false);
}

TEST_CASE("A tilted collider group reclassifies walkable surfaces from world normals", "[first-person][sequence]")
{
    constexpr uint32 PANEL_GROUP = 12;
    // Vertical wall panel at rest; pitching it by +90 degrees around X lays it flat as a walkable deck at Y = 1.
    constexpr Vector3 PANEL_VERTICES[]{
        {-1.0F, 0.0F, 0.0F},
        {1.0F, 0.0F, 0.0F},
        {1.0F, 2.0F, 0.0F},
        {-1.0F, 2.0F, 0.0F},
    };
    constexpr uint32 PANEL_INDICES[]{0, 1, 2, 0, 2, 3};
    const StaticColliderInstance instances[]{
        MakeFloor(),
        {PANEL_VERTICES, PANEL_INDICES, {}, PANEL_GROUP},
    };
    WalkingController controller;
    REQUIRE(controller.Start({instances}, {0.0, EYE_HEIGHT_METRES + 1.2, 1.0}) ==
            WalkingController::StartStatus::Ready);
    ludus::foundation::math::Quaternion pitch;
    REQUIRE(ludus::foundation::math::TryFromAxisAngle({1, 0, 0},
                                                      ludus::foundation::math::DegreesToRadians(90.0F),
                                                      pitch) == ludus::foundation::math::MathStatus::Success);
    REQUIRE(controller.SetGroupPose(PANEL_GROUP, { .TranslationWorld = {0, 1, 0}, .Rotation = pitch }) == true);
    float64 dropMetres = 0;
    REQUIRE(controller.FindFloorBelow(dropMetres) == true);
    CHECK(dropMetres == Catch::Approx(0.2).margin(CONTACT_MARGIN_METRES));

    // Translating the deck below the authored world floor updates mLowestWorldY for FindFloorBelow.
    REQUIRE(controller.SetGroupPose(PANEL_GROUP, { .TranslationWorld = {0, -6, 0}, .Rotation = pitch }) == true);
    REQUIRE(controller.Place({0.0, -3.5, 1.0}) == WalkingController::StartStatus::Ready);
    dropMetres = 0;
    REQUIRE(controller.FindFloorBelow(dropMetres) == true);
    CHECK(dropMetres ==
          Catch::Approx(-3.5 - WalkingDimensions{}.Standing.EyeHeightMetres + 6.0).margin(CONTACT_MARGIN_METRES));
}

TEST_CASE("Replacing several collider groups keeps the walk, never covers the player and lets it fall",
          "[first-person]")
{
    using StartStatus = WalkingController::StartStatus;
    constexpr uint32 FLOOR_GROUP = 1;
    constexpr uint32 WALL_GROUP = 2;
    constexpr uint32 NEW_GROUP = 3;
    constexpr uint32 DEPTH_GROUP = 4;
    StaticColliderInstance floor = MakeFloor();
    floor.Group = FLOOR_GROUP;
    StaticColliderInstance wall = MakeWall();
    wall.Group = WALL_GROUP;
    // A deep floor keeps the fall limit far below, as the bottom of a grid does.
    StaticColliderInstance depth = MakeFloor();
    depth.Group = DEPTH_GROUP;
    constexpr float32 DEPTH_METRES = -20;
    depth.MeshToWorld.Translation = {0, DEPTH_METRES, 0};
    const StaticColliderInstance room[]{floor, wall, depth};
    WalkingController walk;
    Vector3d center{1, 2, 3};
    Vector3d halfExtents{4, 5, 6};
    CHECK(walk.GetBodyBox(center, halfExtents) == false);
    CHECK(center == Vector3d{1, 2, 3});
    CHECK(walk.ReplaceGroups({}, {}) == StartStatus::NoGeometry);
    REQUIRE(walk.Start(room, SPAWN_EYE_WORLD) == StartStatus::Ready);
    REQUIRE(walk.GetBodyBox(center, halfExtents) == true);
    CHECK(halfExtents.X == Catch::Approx(BODY_RADIUS_METRES));
    CHECK(center.Y - halfExtents.Y == Catch::Approx(0).margin(CONTACT_MARGIN_METRES));

    // A wall through the body is refused together with everything else in the call.
    StaticColliderInstance through = wall;
    through.MeshToWorld.Translation = {};
    const uint32 both[]{FLOOR_GROUP, WALL_GROUP};
    const StaticColliderInstance blocking[]{through};
    CHECK(walk.ReplaceGroups(both, blocking) == StartStatus::BodyObstructed);
    const StaticColliderInstance unlisted[]{wall};
    const uint32 floorOnly[]{FLOOR_GROUP};
    CHECK(walk.ReplaceGroups(floorOnly, unlisted) == StartStatus::GeometryUnavailable);
    const uint32 zero[]{0};
    CHECK(walk.ReplaceGroups(zero, {}) == StartStatus::GeometryUnavailable);
    Vector3d eyeWorld;
    for (usize frame = 0; frame < WALK_FRAME_COUNT; ++frame)
    {
        eyeWorld = walk.Advance(WALK_VELOCITY_WORLD, FRAME_SECONDS, false);
    }
    CHECK(eyeWorld.X == Catch::Approx(WALL_DISTANCE_METRES - BODY_RADIUS_METRES).margin(CONTACT_MARGIN_METRES));
    CHECK(eyeWorld.Y == Catch::Approx(EYE_HEIGHT_METRES).margin(CONTACT_MARGIN_METRES));

    // Move the wall to a group the cook did not know; the walk continues to the new wall.
    constexpr float64 NEW_WALL_METRES = 4;
    StaticColliderInstance moved = wall;
    moved.Group = NEW_GROUP;
    moved.MeshToWorld.Translation = {static_cast<float32>(NEW_WALL_METRES), 0, 0};
    const uint32 walls[]{WALL_GROUP, NEW_GROUP};
    const StaticColliderInstance movedWall[]{moved};
    REQUIRE(walk.ReplaceGroups(walls, movedWall) == StartStatus::Ready);
    for (usize frame = 0; frame < WALK_FRAME_COUNT; ++frame)
    {
        eyeWorld = walk.Advance(WALK_VELOCITY_WORLD, FRAME_SECONDS, false);
    }
    CHECK(eyeWorld.X == Catch::Approx(NEW_WALL_METRES - BODY_RADIUS_METRES).margin(CONTACT_MARGIN_METRES));

    // Without the floor the player falls from where it stands instead of returning to the spawn.
    REQUIRE(walk.ReplaceGroups(floorOnly, {}) == StartStatus::Ready);
    constexpr usize FALL_FRAME_COUNT = 30;
    for (usize frame = 0; frame < FALL_FRAME_COUNT; ++frame)
    {
        eyeWorld = walk.Advance({}, FRAME_SECONDS, false);
    }
    CHECK(eyeWorld.Y < 1);
    CHECK(eyeWorld.X == Catch::Approx(NEW_WALL_METRES - BODY_RADIUS_METRES).margin(CONTACT_MARGIN_METRES));

    // A World that lost its last surface can be rebuilt, and the player lands on the new floor.
    const uint32 every[]{FLOOR_GROUP, WALL_GROUP, NEW_GROUP, DEPTH_GROUP};
    REQUIRE(walk.ReplaceGroups(every, {}) == StartStatus::Ready);
    StaticColliderInstance lower = floor;
    constexpr float64 LOWER_METRES = -10;
    lower.MeshToWorld.Translation = {0, static_cast<float32>(LOWER_METRES), 0};
    const StaticColliderInstance rebuilt[]{lower};
    REQUIRE(walk.ReplaceGroups(floorOnly, rebuilt) == StartStatus::Ready);
    for (usize frame = 0; frame < WALK_FRAME_COUNT; ++frame)
    {
        eyeWorld = walk.Advance({}, FRAME_SECONDS, false);
    }
    CHECK(eyeWorld.Y == Catch::Approx(LOWER_METRES + EYE_HEIGHT_METRES).margin(CONTACT_MARGIN_METRES));
}
