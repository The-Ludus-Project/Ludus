#include "world_cell_test_world.h"

#include <ludus/content/world_cells/static_clusters.h>
#include <ludus/foundation/containers/static_array.hpp>

#include <catch2/catch_test_macros.hpp>

namespace ludus::content::world_cell_cook::tests
{
namespace
{
using world_cells::StaticCluster;
using world_cells::StaticClusterTree;
using world_cells::StaticScenery;
using world_cells::WorldCellStatus;

void CheckCleanCook(const StaticClusterTree& tree,
                    const world_cells::WorldCellManifestView& manifest,
                    foundation::BorrowedView<const StaticScenery> scenery)
{
    StaticClusterTree clean;
    uint32 rebuilt = 0;
    REQUIRE(clean.Cook(manifest, scenery, rebuilt) == WorldCellStatus::Ok);
    REQUIRE(rebuilt == clean.GetNodes().GetSize());
    REQUIRE(tree.GetNodes().GetSize() == rebuilt);
    REQUIRE(tree.GetMembers().GetSize() == clean.GetMembers().GetSize());
    CHECK(tree.GetManifestDigest() == clean.GetManifestDigest());
    for (usize i = 0; i < rebuilt; ++i)
    {
        CHECK(tree.GetNodes()[i] == clean.GetNodes()[i]);
    }
    for (usize i = 0; i < tree.GetMembers().GetSize(); ++i)
    {
        CHECK(tree.GetMembers()[i] == clean.GetMembers()[i]);
    }
}
} // namespace

TEST_CASE("Static clusters follow owners once and refit only the old and new ancestor chains", "[world][hlod]")
{
    TestWorld world;
    world.AddBox("a", -150, 10);
    world.AddBox("b", -2, 10, 5); // Spans the zero seam.
    world.AddBox("c", 10, 10);
    world.AddBox("d", 140, 10);
    world.AddBox("dynamic", 140, 10, 20);
    world.AddWorldWide("sky");
    constexpr usize TREE_COUNT = 4;
    const foundation::StaticArray<StaticScenery, TREE_COUNT> scenery{
        {{3, 44, 0.1}, {0, 11, 0.2}, {1, 22, 0.4}, {2, 33, 0.3}}};
    StaticClusterTree tree;
    uint32 rebuilt = 0;
    foundation::Array<uint8> bytes = world.Cook();
    REQUIRE(tree.Cook(OpenManifest(bytes), scenery, rebuilt) == WorldCellStatus::Ok);
    REQUIRE(rebuilt == 7);
    REQUIRE(tree.GetNodes().GetSize() == rebuilt);
    REQUIRE(tree.GetMembers().GetSize() == 4);
    const StaticCluster root = tree.GetNodes()[6];
    CHECK(root.MinimumWorld.X == -151);
    CHECK(root.MaximumWorld.X == 141);
    CHECK(root.MinimumWorld.Y == -5);
    CHECK(root.MaximumWorld.Z == 15);
    CHECK(root.ErrorMetres == 0.4);
    CHECK(tree.GetMembers()[1].Source.SourceId == 22);

    world.Reverse();
    bytes = world.Cook();
    REQUIRE(tree.Cook(OpenManifest(bytes), scenery, rebuilt) == WorldCellStatus::Ok);
    CHECK(rebuilt == 0);

    world.Move("a", -180, 10);
    bytes = world.Cook();
    REQUIRE(tree.Cook(OpenManifest(bytes), scenery, rebuilt) == WorldCellStatus::Ok);
    CHECK(rebuilt == 3); // One leaf, its parent, root.
    CHECK(tree.GetNodes()[6].MinimumWorld.X == -181);
    CheckCleanCook(tree, OpenManifest(bytes), scenery);

    world.Move("b", 7, 10);
    bytes = world.Cook();
    REQUIRE(tree.Cook(OpenManifest(bytes), scenery, rebuilt) == WorldCellStatus::Ok);
    CHECK(rebuilt == 3); // Vacated leaf and its parent disappear. Refit the destination and its ancestors.
    CHECK(tree.GetNodes().GetSize() == 5);
    CheckCleanCook(tree, OpenManifest(bytes), scenery);
    world.Move("b", -2, 10);
    bytes = world.Cook();
    REQUIRE(tree.Cook(OpenManifest(bytes), scenery, rebuilt) == WorldCellStatus::Ok);
    CHECK(rebuilt == 5);
    CheckCleanCook(tree, OpenManifest(bytes), scenery);
}

TEST_CASE("Invalid scenery preserves the accepted cluster tree", "[world][hlod]")
{
    TestWorld world;
    world.AddBox("a", 1, 1);
    world.AddBox("b", 2, 2);
    world.AddWorldWide("sky");
    const foundation::Array<uint8> bytes = world.Cook();
    const world_cells::WorldCellManifestView manifest = OpenManifest(bytes);
    StaticClusterTree tree;
    uint32 rebuilt = 0;
    constexpr usize PAIR = 2;
    foundation::StaticArray<StaticScenery, PAIR> scenery{{{0, 1, 0.1}, {1, 2, 0.2}}};
    REQUIRE(tree.Cook(manifest, scenery, rebuilt) == WorldCellStatus::Ok);
    REQUIRE(rebuilt == 1);
    constexpr usize INVALID_CASES = 6;
    const foundation::StaticArray<StaticScenery, INVALID_CASES> bad{
        {{0, 2, 0.1}, {1, 1, 0.1}, {2, 2, 0.1}, {99, 2, 0.1}, {1, 0, 0.1}, {1, 2, -1}}};
    for (const StaticScenery& source : bad)
    {
        scenery[1] = source;
        CHECK(tree.Cook(manifest, scenery, rebuilt) == WorldCellStatus::InvalidArgument);
        CHECK(tree.GetMembers()[1].Source.SourceId == 2);
        CHECK(tree.GetNodes()[0].ErrorMetres == 0.2);
        CHECK(rebuilt == 1);
    }
    CHECK(tree.Cook(manifest, {}, rebuilt) == WorldCellStatus::Ok);
    CHECK(tree.GetNodes().IsEmpty() == true);
    CHECK(rebuilt == 0);
}
} // namespace ludus::content::world_cell_cook::tests
