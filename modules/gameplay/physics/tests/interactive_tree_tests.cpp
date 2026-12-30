#include "foliage_pages_golden.h"

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/math/quaternion.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>

#include <ludus/content/foliage_pages/foliage_pages.h>
#include <ludus/gameplay/physics/interactive_tree.h>
#include <ludus/physics/collision/convex_shape.h>

#include <catch2/catch_test_macros.hpp>

namespace
{
using namespace ludus::foundation;
using namespace ludus::gameplay::foliage;
namespace pages = ludus::content::foliage_pages;
namespace collision = ludus::physics::collision;
namespace world = ludus::gameplay::world;
using Status = world::Status;
constexpr TreeRecipe RECIPE
{
    .Key = {pages::golden::DOMAIN_ID, -1, -4, 1, 3},
    .SpeciesKey = pages::golden::SPECIES[0].Key,
    .OriginWorld = {4, 2, 10},
    .SampleMetres = 2,
    .HeightMetres = 4,
    .RadiusMetres = 0.25F,
};

struct Forest final
{
    Array<uint8> Bytes;
    pages::FoliagePageSetView Pages;
    world::EntityRegistry Registry;
    collision::GeometryStore Geometry;
    collision::CollisionWorld Collision;

    Forest()
    {
        const pages::FoliagePageSetDescription description = pages::golden::MakeDescription();
        pages::FoliagePageDiagnostic diagnostic;
        usize size = 0;
        REQUIRE(pages::GetFoliagePageSetBytes(description, {}, size, diagnostic) == pages::FoliagePageStatus::Ok);
        REQUIRE(Bytes.TryResize(size) == true);
        usize written = 0;
        REQUIRE(pages::WriteFoliagePageSet(description, {}, Bytes.AsView(), written, diagnostic) ==
                pages::FoliagePageStatus::Ok);
        REQUIRE(pages::ReadFoliagePageSet(Bytes.AsView(),
                                          {RECIPE.Key.Domain, pages::golden::TERRAIN_REVISION},
                                          {},
                                          Pages,
                                          diagnostic) == pages::FoliagePageStatus::Ok);
        REQUIRE(Registry.TryInitialize(1) == Status::Success);
        REQUIRE(Geometry.TryInitialize({2}) == collision::Status::Success);
        REQUIRE(Collision.TryInitialize(Geometry, {1}) == collision::Status::Success);
    }
};
} // namespace

TEST_CASE("Simulation demand owns a scaled tilted trunk at the cooked root", "[physics][foliage]")
{
    Forest forest;
    InteractiveTree tree(forest.Registry, forest.Geometry, forest.Collision);
    REQUIRE(tree.TryInstall(forest.Pages, RECIPE) == Status::Success);
    const TreeFrame& frame = tree.GetFrame();
    CHECK(forest.Collision.GetColliderCount() == 0);
    CHECK(tree.TryCommit(frame.Version, true, TreeAction::Harvest) == Status::MissingComponent);
    REQUIRE(tree.TryCommit(frame.Version, true, TreeAction::UpdateDemand) == Status::Success);
    const TreeFrame resident = frame;
    REQUIRE(tree.TryCommit(frame.Version, true, TreeAction::UpdateDemand) == Status::Success);
    CHECK(frame.Version == resident.Version);
    CHECK(forest.Collision.GetColliderCount() == 1);
    collision::ColliderDescription trunk;
    REQUIRE(forest.Collision.TryGetCollider(frame.Trunk, trunk) == collision::Status::Success);
    collision::ConvexShape shape;
    REQUIRE(forest.Geometry.TryGetConvexShape(trunk.Shape, shape) == collision::Status::Success);
    CHECK(shape.Kind == collision::ConvexShapeKind::Capsule);
    CHECK(math::Abs(shape.RadiusMeters - 0.375) < 1e-6);
    const math::Vector3 axis = math::Rotate(trunk.Pose.OrientationWorld, {0, 1, 0});
    const math::Vector3d axisWorld{static_cast<float64>(axis.X),
                                   static_cast<float64>(axis.Y),
                                   static_cast<float64>(axis.Z)};
    const math::Vector3d footWorld =
        trunk.Pose.PositionWorld - axisWorld * (shape.HalfHeightMeters + shape.RadiusMeters);
    const math::Vector3d expectedWorld{4 - 2.0 / 256, 2 - 300.0 / 1024, 10 - 64};
    CHECK(math::Distance(footWorld, expectedWorld) < 1e-5);
    CHECK(math::Length(frame.RootToWorld.Columns[1] - axis * 1.5F) < 1e-5F);
    {
        collision::CollisionReadView read;
        REQUIRE(forest.Collision.TryAcquireReadView(read) == collision::Status::Success);
        collision::WorldRaycastResult hit;
        REQUIRE(read.RaycastClosest(
                    { .OriginWorld = trunk.Pose.PositionWorld + math::Vector3d{0, 0, 2}, .MaxDistanceMeters = 4 },
                    hit) == collision::Status::Success);
        CHECK(hit.HasHit == true);
        CHECK(hit.Collider == frame.Trunk);
        CHECK(hit.Binding == frame.Version.Session);
        CHECK(tree.TryCommit(frame.Version, true, TreeAction::Harvest) == Status::InvalidPhase);
        CHECK(frame.Version == resident.Version);
        CHECK(forest.Registry.GetAvailable() == 1);
    }
    REQUIRE(tree.TryCommit(frame.Version, false, TreeAction::UpdateDemand) == Status::Success);
    CHECK(forest.Collision.GetColliderCount() == 0);
    CHECK(forest.Geometry.GetShapeCount() == 0);
    REQUIRE(tree.TryCommit(frame.Version, true, TreeAction::UpdateDemand) == Status::Success);
    CHECK(frame.Trunk != resident.Trunk);
    CHECK(tree.TryCommit(resident.Version, true, TreeAction::Harvest) == Status::InvalidPhase);
    CHECK(forest.Collision.GetColliderCount() == 1);
}

TEST_CASE("Harvest promotion and reset are transactional at capacity and across reload", "[physics][foliage]")
{
    Forest forest;
    TreeSave harvested{};
    TreeSave standing{};
    TreeFrame previous;
    {
        InteractiveTree tree(forest.Registry, forest.Geometry, forest.Collision);
        CHECK(tree.TrySave(standing) == false);
        REQUIRE(tree.TryInstall(forest.Pages, RECIPE) == Status::Success);
        const TreeFrame& frame = tree.GetFrame();
        REQUIRE(tree.TrySave(standing) == true);
        REQUIRE(tree.TryCommit(frame.Version, true, TreeAction::UpdateDemand) == Status::Success);
        const TreeFrame before = frame;
        world::EntityId occupant;
        REQUIRE(forest.Registry.TryCreate(occupant) == Status::Success);
        CHECK(tree.TryCommit(frame.Version, true, TreeAction::Harvest) == Status::CapacityExceeded);
        CHECK(frame.Version == before.Version);
        CHECK(frame.Trunk == before.Trunk);
        CHECK(frame.SuppressedKey.Domain == 0);
        CHECK(forest.Collision.GetColliderCount() == 1);
        REQUIRE(forest.Registry.TryRelease(occupant) == Status::Success);
        REQUIRE(tree.TryCommit(frame.Version, true, TreeAction::Harvest) == Status::Success);
        previous = frame;
        CHECK(forest.Registry.IsActive(frame.Harvest) == true);
        CHECK(frame.SuppressedKey == RECIPE.Key);
        CHECK(frame.Trunk.IsNull() == true);
        CHECK(forest.Collision.GetColliderCount() == 0);
        REQUIRE(tree.TryCommit(frame.Version, true, TreeAction::Harvest) == Status::Success);
        CHECK(frame.Version == previous.Version);
        CHECK(tree.TryCommit(before.Version, true, TreeAction::Reset) == Status::InvalidPhase);
        REQUIRE(tree.TrySave(harvested) == true);
    }
    CHECK(forest.Registry.IsAlive(previous.Harvest) == false);
    InteractiveTree restored(forest.Registry, forest.Geometry, forest.Collision);
    TreeRecipe other = RECIPE;
    other.Key = pages::GetFoliageKey(RECIPE.Key.Domain, pages::golden::PLACEMENTS[0]);
    CHECK(restored.TryInstall(forest.Pages, other, &harvested) == Status::InvalidConfiguration);
    REQUIRE(restored.TryInstall(forest.Pages, other, &standing) == Status::InvalidConfiguration);
    TreeSave corrupt = harvested;
    corrupt[1] ^= 1;
    CHECK(restored.TryInstall(forest.Pages, RECIPE, &corrupt) == Status::InvalidConfiguration);
    world::EntityId occupant;
    REQUIRE(forest.Registry.TryCreate(occupant) == Status::Success);
    CHECK(restored.TryInstall(forest.Pages, RECIPE, &harvested) == Status::CapacityExceeded);
    CHECK(restored.GetFrame().Version.Session == 0);
    REQUIRE(forest.Registry.TryRelease(occupant) == Status::Success);
    REQUIRE(restored.TryInstall(forest.Pages, RECIPE, &harvested) == Status::Success);
    const TreeFrame& frame = restored.GetFrame();
    CHECK(restored.TryCommit({previous.Version.Session, frame.Version.Revision}, true, TreeAction::Reset) ==
          Status::InvalidPhase);
    forest.Registry.SetStructuralPhase(false);
    CHECK(restored.TryCommit(frame.Version, false, TreeAction::Reset) == Status::InvalidPhase);
    forest.Registry.SetStructuralPhase(true);
    REQUIRE(restored.TryCommit(frame.Version, true, TreeAction::UpdateDemand) == Status::Success);
    CHECK(frame.SuppressedKey == RECIPE.Key);
    CHECK(frame.Harvest != previous.Harvest);
    CHECK(forest.Registry.IsActive(frame.Harvest) == true);
    CHECK(forest.Collision.GetColliderCount() == 0);

    collision::ShapeHandle shape;
    collision::ColliderHandle blocker;
    REQUIRE(forest.Geometry.TryAddPrimitive(collision::MakeSphereShape(1), shape) == collision::Status::Success);
    REQUIRE(forest.Collision.TryCreateCollider({ .Shape = shape }, blocker) == collision::Status::Success);
    REQUIRE(forest.Geometry.TryRelease(shape) == collision::Status::Success);
    const TreeFrame promoted = frame;
    CHECK(restored.TryCommit(frame.Version, true, TreeAction::Reset) == Status::CapacityExceeded);
    CHECK(frame.Version == promoted.Version);
    CHECK(forest.Registry.IsActive(promoted.Harvest) == true);
    CHECK(forest.Geometry.GetShapeCount() == 1);
    REQUIRE(forest.Collision.TryDestroyCollider(blocker) == collision::Status::Success);
    REQUIRE(restored.TryCommit(frame.Version, true, TreeAction::Reset) == Status::Success);
    CHECK(forest.Registry.IsAlive(promoted.Harvest) == false);
    CHECK(forest.Collision.GetColliderCount() == 1);
    const TreeFrame standingAgain = frame;
    REQUIRE(restored.TryCommit(frame.Version, true, TreeAction::Reset) == Status::Success);
    CHECK(standingAgain.Version == frame.Version);
    CHECK(standingAgain.Trunk == frame.Trunk);
    TreeSave reset{};
    REQUIRE(restored.TrySave(reset) == true);
    CHECK(reset == standing);
}
