#include "world_cell_test_world.h"

#include <catch2/catch_test_macros.hpp>

namespace cook = ludus::content::world_cell_cook;
namespace cells = ludus::content::world_cells;
namespace foundation = ludus::foundation;
namespace format = ludus::content::world_cell_format;

using cells::WorldCellAddress;
using cells::WorldCellDependencyLevel;
using cells::WorldCellReferenceKind;
using cells::WorldCellResidency;
using cook::tests::FindCell;
using cook::tests::FindObject;
using cook::tests::GetEntryFlags;
using cook::tests::GetOwner;
using cook::tests::OpenManifest;
using cook::tests::TestWorld;
using ludus::foundation::uint32;
using ludus::foundation::uint8;
using ludus::foundation::usize;

namespace
{
using ManifestBytes = foundation::Array<uint8>;

constexpr uint32 OWNED_HERE = format::ENTRY_OWNED | format::ENTRY_INTERSECTS;

/// A small town across the X = 0 seam: static objects, a bridge, a lamp that requires its post,
/// always-loaded state, an authored pin and external references.
TestWorld MakeTown()
{
    TestWorld world;
    world.AddAsset("mesh/house", "mesh", 1000);
    world.AddAsset("mesh/bridge", "mesh", 500);
    world.AddAsset("material/stone", "material", 10);
    world.AddAsset("texture/stone", "texture", 4000);
    world.AddAsset("mesh/unused", "mesh", 9);
    world.AddBox("house-west", -64.0, 10.0, 5.0);
    world.AddBox("house-east", 64.0, 10.0, 5.0);
    world.AddBox("bridge", 0.5, 40.0, 10.0);
    world.AddBox("post", -3.0, 60.0);
    world.AddBox("lamp", 3.0, 60.0);
    world.AddBox("far-tree", 700.0, -700.0);
    world.AddBox("banner", -300.0, -300.0).Input.Scope = cook::WorldCellObjectScope::Pinned;
    world.AddWorldWide("sky");
    world.Use("house-west", "mesh/house", WorldCellDependencyLevel::Required);
    world.Use("house-west", "material/stone", WorldCellDependencyLevel::Optional);
    world.Use("house-east", "mesh/house", WorldCellDependencyLevel::Optional);
    world.Use("bridge", "mesh/bridge", WorldCellDependencyLevel::Required);
    world.Use("bridge", "texture/stone", WorldCellDependencyLevel::Optional);
    world.Use("sky", "texture/stone", WorldCellDependencyLevel::Optional);
    world.Require("lamp", "light.fixtureMesh", "post");
    world.Refer("house-east", "music", "asset/theme", WorldCellReferenceKind::External);
    world.Refer("house-west", "door.opens", "far-tree", WorldCellReferenceKind::Symbolic);
    return world;
}
} // namespace

TEST_CASE("Static, always-loaded and boundary-spanning objects get stable owners", "[world-cells][cook]")
{
    const ManifestBytes bytes = MakeTown().Cook();
    const cells::WorldCellManifestView view = OpenManifest(bytes);
    CHECK(view.GetCellCount() == 3);
    CHECK(view.GetString(view.GetHeader().WorldId) == "worlds/test");
    CHECK(GetOwner(view, "house-west") == WorldCellAddress{ .X = -1, .Z = 0 });
    CHECK(GetOwner(view, "house-east") == WorldCellAddress{ .X = 0, .Z = 0 });
    CHECK(GetOwner(view, "far-tree") == WorldCellAddress{ .X = 5, .Z = -6 });

    // The bridge touches both sides of the seam but has one owner, so it activates once.
    CHECK(GetOwner(view, "bridge") == WorldCellAddress{ .X = 0, .Z = 0 });
    CHECK(GetEntryFlags(view, { .X = 0, .Z = 0 }, "bridge") == OWNED_HERE);
    CHECK(GetEntryFlags(view, { .X = -1, .Z = 0 }, "bridge") == format::ENTRY_INTERSECTS);

    CHECK(FindObject(view, "sky").Residency == WorldCellResidency::WorldWide);
    CHECK(FindObject(view, "sky").OwnerCell == format::NO_INDEX);
    CHECK(FindObject(view, "banner").Residency == WorldCellResidency::Pinned);
}

TEST_CASE("Zero belongs to cell 0 and just below it to cell -1", "[world-cells][cook]")
{
    TestWorld world;
    world.AddBox("negative", -0.1, 1.0, 0.0);
    world.AddBox("zero", 0.0, 1.0, 0.0);
    world.AddBox("negative-zero", -0.0, 1.0, 0.0);
    const ManifestBytes bytes = world.Cook();
    const cells::WorldCellManifestView view = OpenManifest(bytes);
    CHECK(GetOwner(view, "negative") == WorldCellAddress{ .X = -1, .Z = 0 });
    CHECK(GetOwner(view, "zero") == WorldCellAddress{ .X = 0, .Z = 0 });
    CHECK(GetOwner(view, "negative-zero") == WorldCellAddress{ .X = 0, .Z = 0 });
}

TEST_CASE("An object that requires another shares its owner and brings it along", "[world-cells][cook]")
{
    const ManifestBytes bytes = MakeTown().Cook();
    const cells::WorldCellManifestView view = OpenManifest(bytes);
    usize post = 0;
    REQUIRE(view.TryFindObject("post", post) == cells::WorldCellStatus::Ok);
    CHECK(FindObject(view, "lamp").Anchor == post);
    CHECK(GetOwner(view, "lamp") == WorldCellAddress{ .X = -1, .Z = 0 });
    CHECK(GetEntryFlags(view, { .X = -1, .Z = 0 }, "lamp") == format::ENTRY_OWNED);
    CHECK(GetEntryFlags(view, { .X = 0, .Z = 0 }, "lamp") == format::ENTRY_INTERSECTS);
    // The post stands in the west cell only. The east cell needs it for its lamp.
    CHECK(GetEntryFlags(view, { .X = 0, .Z = 0 }, "post") == format::ENTRY_REQUIRED);
    CHECK(GetEntryFlags(view, { .X = -1, .Z = 0 }, "post") == (OWNED_HERE | format::ENTRY_REQUIRED));
}

TEST_CASE("A pivot far from the geometry still owns through a touched cell", "[world-cells][cook]")
{
    TestWorld world;
    // Imported meshes often keep the origin of the whole scene as their pivot.
    world.AddBox("statue", 500.0, 500.0).Input.Pivot = ludus::foundation::math::Vector3d{};
    const ManifestBytes bytes = world.Cook();
    const cells::WorldCellManifestView view = OpenManifest(bytes);
    CHECK(view.GetCellCount() == 1);
    CHECK(GetEntryFlags(view, { .X = 3, .Z = 3 }, "statue") == OWNED_HERE);
    CHECK(FindObject(view, "statue").Pivot == ludus::foundation::math::Vector3d{});
}

TEST_CASE("Always-loaded objects keep what they require loaded", "[world-cells][cook]")
{
    TestWorld world;
    world.AddWorldWide("sky");
    world.AddBox("sun-disk", 900.0, 900.0);
    world.AddBox("sun-mount", 901.0, 900.0);
    world.AddBox("dial", -900.0, 10.0);
    world.Require("sky", "disk", "sun-disk");
    world.Require("sun-disk", "mount", "sun-mount");
    world.Require("dial", "follows", "sun-disk");
    const ManifestBytes bytes = world.Cook();
    const cells::WorldCellManifestView view = OpenManifest(bytes);
    CHECK(FindObject(view, "sun-disk").Residency == WorldCellResidency::RequiredByAlwaysLoaded);
    CHECK(FindObject(view, "sun-mount").Residency == WorldCellResidency::RequiredByAlwaysLoaded);
    // The dial requires an object that is always there, so it stays in its own cell.
    CHECK(GetOwner(view, "dial") == WorldCellAddress{ .X = -8, .Z = 0 });
    CHECK(view.GetCellCount() == 1);
}

TEST_CASE("External and symbolic references survive without joining groups", "[world-cells][cook]")
{
    const ManifestBytes bytes = MakeTown().Cook();
    const cells::WorldCellManifestView view = OpenManifest(bytes);
    cells::WorldCellReference reference;
    REQUIRE(view.TryGetReference(FindObject(view, "house-east").FirstReference, reference) ==
            cells::WorldCellStatus::Ok);
    CHECK(reference.Kind == WorldCellReferenceKind::External);
    CHECK(reference.Object == format::NO_INDEX);
    CHECK(view.GetString(reference.Relation) == "music");
    CHECK(view.GetString(reference.Target) == "asset/theme");

    REQUIRE(view.TryGetReference(FindObject(view, "house-west").FirstReference, reference) ==
            cells::WorldCellStatus::Ok);
    CHECK(reference.Kind == WorldCellReferenceKind::Symbolic);
    CHECK(view.GetString(reference.Target) == "far-tree");
    CHECK(GetEntryFlags(view, { .X = -1, .Z = 0 }, "far-tree") == 0);
}

TEST_CASE("Cell dependencies are the strongest use across the activation set", "[world-cells][cook]")
{
    const ManifestBytes bytes = MakeTown().Cook();
    const cells::WorldCellManifestView view = OpenManifest(bytes);
    // West: house (required) and bridge (required), stone material and texture (optional).
    const cells::WorldCell west = FindCell(view, { .X = -1, .Z = 0 });
    CHECK(west.RequiredBytes == 1500);
    CHECK(west.OptionalBytes == 4010);
    // East uses the same house mesh only optionally.
    const cells::WorldCell east = FindCell(view, { .X = 0, .Z = 0 });
    CHECK(east.RequiredBytes == 500);
    CHECK(east.OptionalBytes == 5000);
    CHECK(view.GetHeader().AlwaysLoadedOptionalBytes == 4000);
    CHECK(view.GetHeader().AlwaysLoadedRequiredBytes == 0);
    // The unused asset is not part of the World.
    CHECK(view.GetDependencyCount() == 4);
}

TEST_CASE("Reordering the source and repeating the cook give identical bytes", "[world-cells][cook]")
{
    TestWorld world = MakeTown();
    const ManifestBytes first = world.Cook();
    CHECK(cook::tests::AreBytesEqual(first, world.Cook()) == true);
    world.Reverse();
    CHECK(cook::tests::AreBytesEqual(first, world.Cook()) == true);

    // A repeated record says nothing new.
    world.Require("lamp", "light.fixtureMesh", "post");
    world.Use("house-west", "mesh/house", WorldCellDependencyLevel::Optional);
    CHECK(cook::tests::AreBytesEqual(first, world.Cook()) == true);
}

TEST_CASE("An edit across the negative seam changes only the cells it touches", "[world-cells][cook]")
{
    TestWorld world = MakeTown();
    const ManifestBytes before = world.Cook();
    world.Move("house-west", -200.0, 10.0);
    const ManifestBytes after = world.Cook();

    cells::WorldCellComparison comparison;
    REQUIRE(cells::CompareWorldCellManifests(OpenManifest(before), OpenManifest(after), comparison) ==
            cells::WorldCellStatus::Ok);
    CHECK(comparison.UnchangedCells == 2);
    CHECK(comparison.IsAlwaysLoadedChanged == false);
    REQUIRE(comparison.Changes.GetSize() == 2);
    CHECK(comparison.Changes[0].Address == WorldCellAddress{ .X = -2, .Z = 0 });
    CHECK(comparison.Changes[0].Kind == cells::WorldCellChangeKind::Added);
    CHECK(comparison.Changes[1].Address == WorldCellAddress{ .X = -1, .Z = 0 });
    CHECK(comparison.Changes[1].Kind == cells::WorldCellChangeKind::Changed);

    // The edited World equals a World that was always authored this way.
    TestWorld clean = MakeTown();
    clean.Reverse();
    clean.Move("house-west", -200.0, 10.0);
    CHECK(cook::tests::AreBytesEqual(after, clean.Cook()) == true);

    // Undoing the edit restores the first manifest.
    world.Move("house-west", -64.0, 10.0);
    CHECK(cook::tests::AreBytesEqual(before, world.Cook()) == true);
}

TEST_CASE("Moving an object over the seam changes both sides and nothing else", "[world-cells][cook]")
{
    TestWorld world = MakeTown();
    const ManifestBytes before = world.Cook();
    world.Move("house-east", -64.0, 30.0);
    const ManifestBytes after = world.Cook();
    cells::WorldCellComparison comparison;
    REQUIRE(cells::CompareWorldCellManifests(OpenManifest(before), OpenManifest(after), comparison) ==
            cells::WorldCellStatus::Ok);
    CHECK(comparison.UnchangedCells == 1);
    CHECK(comparison.Changes.GetSize() == 2);
    CHECK(GetOwner(OpenManifest(after), "house-east") == WorldCellAddress{ .X = -1, .Z = 0 });
}

TEST_CASE("New content changes the cells that use it and the always-loaded set only when it is used there",
          "[world-cells][cook]")
{
    TestWorld world = MakeTown();
    const ManifestBytes before = world.Cook();
    world.AddBox("aa-new", 700.0, -700.0);
    const ManifestBytes added = world.Cook();
    cells::WorldCellComparison comparison;
    REQUIRE(cells::CompareWorldCellManifests(OpenManifest(before), OpenManifest(added), comparison) ==
            cells::WorldCellStatus::Ok);
    // The new object shifts every table index, which no other identity may notice.
    REQUIRE(comparison.Changes.GetSize() == 1);
    CHECK(comparison.Changes[0].Address == WorldCellAddress{ .X = 5, .Z = -6 });
    CHECK(comparison.IsAlwaysLoadedChanged == false);

    world.Get("sky").Input.SourceDigest.Data[1] ^= 1;
    const ManifestBytes recolored = world.Cook();
    REQUIRE(cells::CompareWorldCellManifests(OpenManifest(added), OpenManifest(recolored), comparison) ==
            cells::WorldCellStatus::Ok);
    CHECK(comparison.Changes.IsEmpty() == true);
    CHECK(comparison.IsAlwaysLoadedChanged == true);
}

TEST_CASE("A World without spatial objects cooks to a manifest without cells", "[world-cells][cook]")
{
    TestWorld world;
    const ManifestBytes empty = world.Cook();
    CHECK(OpenManifest(empty).GetCellCount() == 0);
    world.AddWorldWide("sky");
    const ManifestBytes sky = world.Cook();
    CHECK(OpenManifest(sky).GetCellCount() == 0);
    CHECK(OpenManifest(sky).GetObjectCount() == 1);
}

TEST_CASE("The manifest names the partition that addressed it", "[world-cells][cook]")
{
    constexpr ludus::foundation::float64 COARSE_CELL_SIZE = 256.0;
    TestWorld world = MakeTown();
    cook::RegularGridPartition coarse;
    REQUIRE(cook::RegularGridPartition::TryCreate({ .CellSizeX = COARSE_CELL_SIZE, .CellSizeZ = COARSE_CELL_SIZE },
                                                  coarse) == true);
    ManifestBytes manifest;
    cook::WorldCellCookReport report;
    REQUIRE(world.Cook(coarse, {}, manifest, report) == cook::WorldCellCookStatus::Ok);
    const cells::WorldCellManifestHeader header = OpenManifest(manifest).GetHeader();
    CHECK(header.GeneratorVersion == cook::WORLD_CELL_COOK_GENERATOR_VERSION);
    CHECK(header.Partition.Kind == format::PARTITION_REGULAR_GRID);
    CHECK(header.Partition.Parameters[0] == COARSE_CELL_SIZE);
    const ManifestBytes fine = world.Cook();
    CHECK(OpenManifest(fine).GetHeader().SourceDigest == header.SourceDigest);
}
