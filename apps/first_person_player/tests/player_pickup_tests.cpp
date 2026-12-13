#include "player_pickup.h"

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
} // namespace ludus::first_person::tests
