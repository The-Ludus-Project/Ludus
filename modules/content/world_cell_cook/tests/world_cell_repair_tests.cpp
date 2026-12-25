#include "world_cell_test_world.h"

#include <catch2/catch_test_macros.hpp>

#include <limits>

namespace cook = ludus::content::world_cell_cook;
namespace cells = ludus::content::world_cells;
namespace foundation = ludus::foundation;

using cells::WorldCellDependencyLevel;
using cells::WorldCellReferenceKind;
using cook::WorldCellCookReport;
using cook::WorldCellCookStatus;
using cook::WorldCellProblemKind;
using cook::tests::OpenManifest;
using cook::tests::TestWorld;
using ludus::foundation::uint8;
using ludus::foundation::usize;

namespace
{
using ManifestBytes = foundation::Array<uint8>;

/// Pins what the report proposes and expects the World to cook.
void RequireRepairCooks(TestWorld& inoutWorld,
                        const cook::WorldCellCookSettings& settings,
                        const WorldCellCookReport& report)
{
    REQUIRE(report.SuggestedPins.IsEmpty() == false);
    const cook::WorldCellCookInput input = inoutWorld.MakeInput();
    foundation::Array<std::string_view> pins;
    for (const usize index : report.SuggestedPins)
    {
        pins.Add(input.Objects[index].Id);
    }
    for (const std::string_view pin : pins)
    {
        inoutWorld.Get(pin).Input.Scope = cook::WorldCellObjectScope::Pinned;
    }
    ManifestBytes manifest;
    WorldCellCookReport repaired;
    REQUIRE(inoutWorld.Cook(cook::RegularGridPartition{}, settings, manifest, repaired) == WorldCellCookStatus::Ok);
    for (const std::string_view pin : pins)
    {
        CHECK(cook::tests::FindObject(OpenManifest(manifest), pin).Residency == cells::WorldCellResidency::Pinned);
    }
}
} // namespace

TEST_CASE("An oversized group names its members and a pin that repairs it", "[world-cells][repair]")
{
    TestWorld world;
    world.AddBox("switchboard", 0.0, 0.0);
    world.AddBox("lamp-far", 3000.0, 0.0);
    world.AddBox("lamp-near", 5.0, 0.0);
    world.AddBox("bystander", 10.0, 0.0);
    world.Require("lamp-far", "controller", "switchboard");
    world.Require("lamp-near", "controller", "switchboard");

    ManifestBytes manifest;
    manifest.Add(1);
    WorldCellCookReport report;
    REQUIRE(world.Cook(cook::RegularGridPartition{}, {}, manifest, report) == WorldCellCookStatus::OversizedGroup);
    // The caller's previous manifest is untouched.
    CHECK(manifest.GetSize() == 1);
    REQUIRE(report.Groups.GetSize() == 1);
    const cook::WorldCellOversizedGroup& group = report.Groups[0];
    CHECK(group.Anchor == world.GetIndex("switchboard"));
    CHECK(group.HasTooManyCells == true);
    CHECK(group.HasTooManyBytes == false);
    CHECK(group.Cells == 50);
    REQUIRE(group.MemberCount == 3);
    CHECK(report.Members[group.FirstMember] == world.GetIndex("lamp-far"));
    CHECK(report.Members[group.FirstMember + 1] == world.GetIndex("lamp-near"));
    CHECK(report.Members[group.FirstMember + 2] == world.GetIndex("switchboard"));
    REQUIRE(report.SuggestedPins.GetSize() == 1);
    CHECK(report.SuggestedPins[0] == world.GetIndex("switchboard"));
    RequireRepairCooks(world, {}, report);
}

TEST_CASE("One object that covers too many cells is its own oversized group", "[world-cells][repair]")
{
    TestWorld world;
    world.AddBox("ground", 0.0, 0.0, 2000.0);
    world.AddBox("rock", 50.0, 50.0);
    ManifestBytes manifest;
    WorldCellCookReport report;
    REQUIRE(world.Cook(cook::RegularGridPartition{}, {}, manifest, report) == WorldCellCookStatus::OversizedGroup);
    REQUIRE(report.Groups.GetSize() == 1);
    CHECK(report.Groups[0].MemberCount == 1);
    RequireRepairCooks(world, {}, report);
}

TEST_CASE("Splitting an oversized object is the other repair", "[world-cells][repair]")
{
    TestWorld world;
    world.AddBox("wall", 0.0, 0.0, 600.0);
    ManifestBytes manifest;
    WorldCellCookReport report;
    REQUIRE(world.Cook(cook::RegularGridPartition{}, {}, manifest, report) == WorldCellCookStatus::OversizedGroup);
    world.Remove("wall");
    world.AddBox("wall-a", -400.0, 0.0, 100.0);
    world.AddBox("wall-b", 0.0, 0.0, 100.0);
    world.AddBox("wall-c", 400.0, 0.0, 100.0);
    CHECK(OpenManifest(world.Cook()).IsValid() == true);
}

TEST_CASE("A group's distinct dependency bytes are bounded too", "[world-cells][repair]")
{
    TestWorld world;
    world.AddAsset("mesh/shared", "mesh", 600);
    world.AddAsset("mesh/extra", "mesh", 500);
    world.AddBox("base", 1.0, 1.0);
    world.AddBox("top", 2.0, 2.0);
    world.Require("top", "parent", "base");
    world.Use("base", "mesh/shared", WorldCellDependencyLevel::Required);
    world.Use("top", "mesh/shared", WorldCellDependencyLevel::Required);
    ManifestBytes manifest;
    WorldCellCookReport report;
    const cook::WorldCellCookSettings settings{ .MaximumGroupBytes = 1000 };
    // Shared bytes count once.
    REQUIRE(world.Cook(cook::RegularGridPartition{}, settings, manifest, report) == WorldCellCookStatus::Ok);
    world.Use("top", "mesh/extra", WorldCellDependencyLevel::Optional);
    REQUIRE(world.Cook(cook::RegularGridPartition{}, settings, manifest, report) ==
            WorldCellCookStatus::OversizedGroup);
    REQUIRE(report.Groups.GetSize() == 1);
    CHECK(report.Groups[0].Bytes == 1100);
    CHECK(report.Groups[0].HasTooManyBytes == true);
    CHECK(report.Groups[0].HasTooManyCells == false);
}

TEST_CASE("The pin repair follows a chain and a cycle until every group fits", "[world-cells][repair]")
{
    TestWorld world;
    constexpr ludus::foundation::float64 SPACING = 5000.0;
    world.AddBox("a", 0.0, 0.0);
    world.AddBox("b", SPACING, 0.0);
    world.AddBox("c", 2.0 * SPACING, 0.0);
    world.AddBox("d", 0.0, SPACING);
    world.AddBox("e", SPACING, SPACING);
    world.Require("a", "next", "b");
    world.Require("b", "next", "c");
    world.Require("d", "next", "e");
    world.Require("e", "next", "d");
    ManifestBytes manifest;
    WorldCellCookReport report;
    REQUIRE(world.Cook(cook::RegularGridPartition{}, {}, manifest, report) == WorldCellCookStatus::OversizedGroup);
    REQUIRE(report.Groups.GetSize() == 2);
    CHECK(report.Groups[0].Anchor == world.GetIndex("c"));
    // A cycle has no member that requires nothing, so its first ID anchors it.
    CHECK(report.Groups[1].Anchor == world.GetIndex("d"));
    REQUIRE(report.SuggestedPins.GetSize() == 3);
    RequireRepairCooks(world, {}, report);
}

TEST_CASE("Broken links are rejected with their owner and keep the previous manifest", "[world-cells][repair]")
{
    TestWorld world;
    world.AddBox("lamp", 0.0, 0.0);
    world.AddBox("door", 5.0, 0.0);
    ManifestBytes manifest = world.Cook();
    const ManifestBytes previous = world.Cook();
    world.Refer("door", "music", "elsewhere", WorldCellReferenceKind::External);
    world.Require("lamp", "light.fixtureMesh", "post");
    world.Refer("door", "opens", "gate", WorldCellReferenceKind::Symbolic);
    world.Use("door", "mesh/door", WorldCellDependencyLevel::Required);
    WorldCellCookReport report;
    REQUIRE(world.Cook(cook::RegularGridPartition{}, {}, manifest, report) == WorldCellCookStatus::InvalidWorld);
    CHECK(cook::tests::AreBytesEqual(manifest, previous) == true);
    CHECK(report.ProblemCount == 3);
    REQUIRE(report.Problems.GetSize() == 3);
    CHECK(report.Problems[0].Kind == WorldCellProblemKind::MissingTarget);
    CHECK(report.Problems[0].Object == world.GetIndex("door"));
    CHECK(report.Problems[0].Item == 1);
    CHECK(report.Problems[1].Kind == WorldCellProblemKind::MissingDependency);
    CHECK(report.Problems[2].Kind == WorldCellProblemKind::MissingTarget);
    CHECK(report.Problems[2].Object == world.GetIndex("lamp"));
}

TEST_CASE("Unusable records are reported by kind", "[world-cells][repair]")
{
    TestWorld world;
    world.AddBox("same", 0.0, 0.0);
    world.AddBox("same", 5.0, 0.0);
    world.AddBox("", 5.0, 0.0);
    world.AddBox("inverted", 0.0, 0.0, -1.0);
    world.AddBox("unnamed", std::numeric_limits<ludus::foundation::float64>::quiet_NaN(), 0.0);
    world.AddBox("blank", 0.0, 0.0);
    world.Refer("blank", "", "same", WorldCellReferenceKind::Required);
    world.AddAsset("mesh/a", "mesh", 1);
    world.AddAsset("mesh/a", "mesh", 1);
    world.AddAsset("mesh/b", "", 1);
    ManifestBytes manifest;
    WorldCellCookReport report;
    REQUIRE(world.Cook(cook::RegularGridPartition{}, {}, manifest, report) == WorldCellCookStatus::InvalidWorld);
    const auto countKind = [&report](WorldCellProblemKind kind) {
        usize count = 0;
        for (const cook::WorldCellProblem& problem : report.Problems)
        {
            count += problem.Kind == kind ? 1 : 0;
        }
        return count;
    };
    CHECK(countKind(WorldCellProblemKind::ObjectId) == 1);
    CHECK(countKind(WorldCellProblemKind::DuplicateObject) == 1);
    CHECK(countKind(WorldCellProblemKind::ObjectBounds) == 2);
    CHECK(countKind(WorldCellProblemKind::ReferenceText) == 1);
    CHECK(countKind(WorldCellProblemKind::DuplicateAsset) == 1);
    CHECK(countKind(WorldCellProblemKind::AssetText) == 1);

    TestWorld distant;
    distant.AddBox("beyond", 1.0e15, 0.0);
    REQUIRE(distant.Cook(cook::RegularGridPartition{}, {}, manifest, report) == WorldCellCookStatus::InvalidWorld);
    REQUIRE(report.Problems.GetSize() == 1);
    CHECK(report.Problems[0].Kind == WorldCellProblemKind::ObjectOutOfRange);
    CHECK(manifest.IsEmpty() == true);
}

TEST_CASE("Long problem lists are bounded but counted", "[world-cells][repair]")
{
    TestWorld world;
    world.AddBox("hub", 0.0, 0.0);
    constexpr usize BROKEN_COUNT = cook::MAX_REPORTED_PROBLEMS + 10;
    for (usize i = 0; i < BROKEN_COUNT; ++i)
    {
        world.Require("hub", "link", "missing");
    }
    ManifestBytes manifest;
    WorldCellCookReport report;
    REQUIRE(world.Cook(cook::RegularGridPartition{}, {}, manifest, report) == WorldCellCookStatus::InvalidWorld);
    CHECK(report.Problems.GetSize() == cook::MAX_REPORTED_PROBLEMS);
    CHECK(report.ProblemCount == BROKEN_COUNT);
}

TEST_CASE("Invalid settings are rejected before the World is read", "[world-cells][repair]")
{
    TestWorld world;
    world.AddBox("rock", 0.0, 0.0);
    ManifestBytes manifest;
    WorldCellCookReport report;
    CHECK(world.Cook(cook::RegularGridPartition{}, { .MaximumGroupCells = 0 }, manifest, report) ==
          WorldCellCookStatus::InvalidArgument);
    CHECK(world.Cook(cook::RegularGridPartition{},
                     { .MaximumGroupCells = cook::LARGEST_MAXIMUM_GROUP_CELLS + 1 },
                     manifest,
                     report) == WorldCellCookStatus::InvalidArgument);
    CHECK(manifest.IsEmpty() == true);
}
