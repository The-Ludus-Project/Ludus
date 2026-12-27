#include "player_flashlight.h"
#include "player_pickup.h"
#include "player_switch.h"
#include <ludus/content/scene_format/playable_world.h>

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/parsing/json.hpp>

#include <catch2/catch_test_macros.hpp>

namespace ludus::first_person::tests
{
using namespace foundation;
using gameplay::traversal::StaticColliderInstance;
using gameplay::traversal::WalkingController;

TEST_CASE("A pickup binds every part by entity and only retains an accepted exclusion", "[world-pickup]")
{
    constexpr usize VERTICES = 4;
    constexpr usize INDICES = 6;
    constexpr usize COLLIDERS = 2;
    constexpr StaticArray<math::Vector3, VERTICES> FLOOR{{{-10, 0, -10}, {-10, 0, 10}, {10, 0, -10}, {10, 0, 10}}};
    constexpr StaticArray<math::Vector3, VERTICES> WALL{{{-1, 0, -2}, {1, 0, -2}, {-1, 4, -2}, {1, 4, -2}}};
    constexpr StaticArray<uint32, INDICES> QUAD{{0, 1, 2, 2, 1, 3}};
    const StaticArray<StaticColliderInstance, COLLIDERS> colliders{{{FLOOR, QUAD, {}}, {WALL, QUAD, {}}}};
    constexpr math::Vector3d EYE_WORLD{0, 1.6, -1};
    WalkingController walk;
    REQUIRE(walk.Start(colliders, EYE_WORLD) == WalkingController::StartStatus::Ready);
    PlayableSnapshot snapshot;
    parsing::ParseError error;
    REQUIRE(snapshot.Manifest.Read(R"({"world":"blue","objects":[
        {"entity":"shard","staticCollider":false},{"entity":"wall","staticCollider":true},
        {"entity":"shard","staticCollider":false}]})",
                                   error) == parsing::ParseStatus::Ok);
    PlayerScene scene;
    constexpr usize ITEM_COUNT = 3;
    REQUIRE(scene.Items.TryResize(ITEM_COUNT));
    PlayerPickups pickups;
    WorldPickup grant{"blue", "shard", {0, 1.6, -2.5}, 2, true};
    REQUIRE(pickups.Open({&grant, 1}, snapshot, scene));
    CHECK(pickups.FindReachableOrNull(EYE_WORLD, walk) == nullptr);
    constexpr math::Vector3d CLEAR_EYE_WORLD{0, 1.6, -3};
    REQUIRE(walk.Place(CLEAR_EYE_WORLD) == WalkingController::StartStatus::Ready);
    PickupBinding* bindingOrNull = pickups.FindReachableOrNull(CLEAR_EYE_WORLD, walk);
    REQUIRE(bindingOrNull != nullptr);
    bindingOrNull->SetExcluded(true, scene);
    CHECK(scene.Items[0].IsIntentionallyExcluded == true);
    CHECK(scene.Items[1].IsIntentionallyExcluded == false);
    CHECK(scene.Items[2].IsIntentionallyExcluded == true);
    bindingOrNull->Finish(false, scene);
    CHECK(grant.IsRetained == false);
    CHECK(scene.Items[0].IsIntentionallyExcluded == false);
    CHECK(scene.Items[2].IsIntentionallyExcluded == false);
    REQUIRE(pickups.FindReachableOrNull(CLEAR_EYE_WORLD, walk) == bindingOrNull);
    bindingOrNull->SetExcluded(true, scene);
    bindingOrNull->Finish(true, scene);
    CHECK(grant.IsRetained == true);
    CHECK(pickups.FindReachableOrNull(CLEAR_EYE_WORLD, walk) == nullptr);

    // A newly prepared snapshot can reorder the same entity or change its part count.
    REQUIRE(snapshot.Manifest.Read(R"({"world":"blue","objects":[
        {"entity":"wall","staticCollider":true},{"entity":"shard","staticCollider":false}]})",
                                   error) == parsing::ParseStatus::Ok);
    PlayerScene returned;
    REQUIRE(returned.Items.TryResize(2));
    REQUIRE(pickups.Open({&grant, 1}, snapshot, returned));
    CHECK(returned.Items[0].IsIntentionallyExcluded == false);
    CHECK(returned.Items[1].IsIntentionallyExcluded == true);
    CHECK(pickups.FindReachableOrNull(CLEAR_EYE_WORLD, walk) == nullptr);
}
TEST_CASE("Flashlight uses the bound action, rotates its mount and carries only accepted changes",
          "[world-pickup][flashlight]")
{
    PlayableSnapshot snapshot;
    parsing::ParseError error;
    REQUIRE(snapshot.Manifest.Read(R"({"world":"hall","objects":[{"entity":"torch","staticCollider":false}]})",
                                   error) == parsing::ParseStatus::Ok);
    PlayerBehaviorBinding rule;
    rule.Player = "eye";
    rule.Pickup = "torch";
    rule.Action = content::scene_format::PLAYABLE_LANTERN_ACTION;
    rule.LightSourceId = 12;
    rule.OffsetView = {1, 2, -1};
    rule.ShouldStartOn = true;
    REQUIRE(snapshot.Behaviors.TryAdd(Move(rule)));
    PlayerSpawn spawn;
    spawn.Entity = "eye";
    PlayerScene scene;
    REQUIRE(scene.Items.TryResize(1));
    constexpr graphics::renderer::DirectLight SPOT
    {
        .SourceId = 12,
        .Kind = graphics::renderer::LightKind::Spot,
        .Intensity = 20,
        .Range = 6,
    };
    REQUIRE(scene.Lights.TryAdd(SPOT));
    PlayerFlashlight lamp;
    REQUIRE(lamp.Open(snapshot, spawn, FlashlightState::Available, scene));
    REQUIRE(scene.Lights[0].Intensity == 0);
    WorldPickup* grantOrNull = lamp.GetPickupOrNull();
    REQUIRE(grantOrNull != nullptr);
    PickupBinding pickup{ .Grant = *grantOrNull, .Objects = {} };
    REQUIRE(pickup.Objects.TryAdd(0));
    input::InputSystem keyboard;
    constexpr input::Binding BINDINGS[]{{ .Action = FLASHLIGHT_ACTION, .PhysicalKey = input::Key::KeyF },
                                        { .Action = LANTERN_ACTION, .PhysicalKey = input::Key::KeyL }};
    REQUIRE(keyboard.ReplaceBindings({ .Bindings = BINDINGS }) == input::BindingStatus::Ok);
    keyboard.RequestReset(input::ResetReason::FocusEntered, { .Focused = true });
    REQUIRE(keyboard.ConsumeStep(1) == input::StepStatus::Ok);
    const auto press = [&](input::KeyboardRecord record, uint64 step) {
        static_cast<void>(keyboard.Ingest(record));
        REQUIRE(keyboard.ConsumeStep(step) == input::StepStatus::Ok);
        return lamp.GetPressedOrNull(keyboard);
    };
    CHECK(press({ .PhysicalKey = input::Key::KeyL }, 2) == nullptr);
    pickup.SetExcluded(true, scene);
    REQUIRE(lamp.StagePickup(pickup, scene));
    CHECK(scene.Lights[0].Intensity == 20);
    pickup.Finish(false, scene);
    lamp.Finish(false, scene);
    CHECK(scene.Lights[0].Intensity == 0);
    CHECK(scene.Items[0].IsIntentionallyExcluded == false);
    CHECK(lamp.GetState() == FlashlightState::Available);
    pickup.SetExcluded(true, scene);
    REQUIRE(lamp.StagePickup(pickup, scene));
    pickup.Finish(true, scene);
    lamp.Finish(true, scene);
    CHECK(lamp.GetState() == FlashlightState::CarriedOn);
    CHECK(lamp.StagePickup(pickup, scene) == false);
    CHECK(press({ .PhysicalKey = input::Key::KeyL, .Repeat = true }, 3) == nullptr);
    CHECK(press({ .Transition = input::KeyTransition::Up, .PhysicalKey = input::Key::KeyL }, 4) == nullptr);
    CHECK(press({ .PhysicalKey = input::Key::KeyF }, 5) == nullptr);
    REQUIRE(press({ .PhysicalKey = input::Key::KeyL }, 6) == &snapshot.Behaviors[0]);
    TogglePlayerLight(SPOT.Intensity, scene.Lights[0]);
    lamp.Finish(true, scene);
    CHECK(lamp.GetState() == FlashlightState::CarriedOff);
    CHECK(press({ .PhysicalKey = input::Key::KeyL, .Repeat = true }, 7) == nullptr);
    PlayerFlashlight next;
    PlayerScene destination;
    REQUIRE(destination.Lights.TryAdd(SPOT));
    REQUIRE(destination.Items.TryResize(1));
    REQUIRE(next.Open(snapshot, spawn, lamp.GetState(), destination));
    PlayerPickups pickups;
    REQUIRE(pickups.Open({}, snapshot, destination, next.GetPickupOrNull()));
    CHECK(destination.Items[0].IsIntentionallyExcluded == true);
    CHECK(destination.Lights[0].Intensity == 0);
    TogglePlayerLight(SPOT.Intensity, destination.Lights[0]);
    next.Finish(true, destination);
    next.Mount({2, 1, 0}, {}, destination);
    CHECK(destination.Lights[0].Position == math::Vector3{3, 3, -1});
    next.Mount({4, 1, 2}, {0, 1, 0, 0}, destination);
    CHECK(destination.Lights[0].Position == math::Vector3{3, 3, 3});
    CHECK(destination.Lights[0].Direction == math::Vector3{0, 0, 1});
    CHECK(destination.Lights[0].Range == SPOT.Range);
    CHECK(destination.Lights[0].Intensity == SPOT.Intensity);
    PlayerFlashlight fresh;
    REQUIRE(fresh.Open(snapshot, spawn, FlashlightState::Available, destination));
    REQUIRE(pickups.Open({}, snapshot, destination, fresh.GetPickupOrNull()));
    CHECK(fresh.GetState() == FlashlightState::Available);
    CHECK(destination.Lights[0].Intensity == 0);
}
} // namespace ludus::first_person::tests
