#include <ludus/foundation/base/core.h>

#include <ludus/content/world_cells/world_cells.h>

#include <catch2/catch_test_macros.hpp>

#include <limits>
#include <string_view>

namespace cells = ludus::content::world_cells;
namespace format = ludus::content::world_cell_format;
namespace foundation = ludus::foundation;

using cells::WorldCellDependencyLevel;
using cells::WorldCellDiagnostic;
using cells::WorldCellIssue;
using cells::WorldCellManifestView;
using cells::WorldCellReferenceKind;
using cells::WorldCellResidency;
using cells::WorldCellStatus;
using ludus::foundation::uint32;
using ludus::foundation::uint8;
using ludus::foundation::usize;

namespace
{
using ManifestBytes = foundation::Array<uint8>;

constexpr ludus::foundation::float64 CELL_SIZE = 10.0;

/// String indices of the fixture, in byte order.
enum TextIndex : uint8
{
    TEXT_BRIDGE,
    TEXT_LAMP,
    TEXT_MESH,
    TEXT_MESH_A,
    TEXT_MESH_B,
    TEXT_PARENT,
    TEXT_POST,
    TEXT_SKY,
    TEXT_THEME,
    TEXT_WORLD,
};

/// Object indices of the fixture, in ID order.
enum ObjectIndex : uint8
{
    OBJECT_BRIDGE,
    OBJECT_LAMP,
    OBJECT_POST,
    OBJECT_SKY,
};

/// Two cells across the X = 0 seam. The bridge touches both, the lamp requires the post beside it,
/// and the sky is always loaded.
struct Fixture final
{
    foundation::Array<std::string_view>
        Strings{"bridge", "lamp", "mesh", "mesh/a", "mesh/b", "parent", "post", "sky", "theme", "world"};
    foundation::Array<cells::WorldCell> Cells;
    foundation::Array<cells::WorldCellObject> Objects;
    foundation::Array<cells::WorldCellEntry> Entries;
    foundation::Array<cells::WorldCellReference> References;
    foundation::Array<cells::WorldCellDependency> Dependencies;
    foundation::Array<cells::WorldCellDependencyUse> ObjectUses;
    foundation::Array<cells::WorldCellDependencyUse> CellUses;
    cells::WorldCellPartitionIdentity Partition
    {
        .Kind = format::PARTITION_REGULAR_GRID,
        .Version = 1,
        .Parameters = {},
    };
    uint32 GeneratorVersion = 1;
    uint32 WorldId = TEXT_WORLD;

    Fixture()
    {
        Cells.Resize(2);
        Cells[0].Address = { .X = -1, .Z = 0 };
        Cells[0].Bounds = { .MinimumX = -CELL_SIZE, .MinimumZ = 0.0, .MaximumX = 0.0, .MaximumZ = CELL_SIZE };
        Cells[0].EntryCount = 1;
        Cells[0].UseCount = 1;
        Cells[1].Address = { .X = 0, .Z = 0 };
        Cells[1].Bounds = { .MinimumX = 0.0, .MinimumZ = 0.0, .MaximumX = CELL_SIZE, .MaximumZ = CELL_SIZE };
        Cells[1].FirstEntry = 1;
        Cells[1].EntryCount = 3;
        Cells[1].FirstUse = 1;
        Cells[1].UseCount = 2;

        Objects.Resize(4);
        Objects[OBJECT_BRIDGE].Id = TEXT_BRIDGE;
        Objects[OBJECT_BRIDGE].OwnerCell = 0;
        Objects[OBJECT_BRIDGE].Anchor = OBJECT_BRIDGE;
        Objects[OBJECT_BRIDGE].UseCount = 1;
        Objects[OBJECT_LAMP].Id = TEXT_LAMP;
        Objects[OBJECT_LAMP].OwnerCell = 1;
        Objects[OBJECT_LAMP].Anchor = OBJECT_POST;
        Objects[OBJECT_LAMP].ReferenceCount = 2;
        Objects[OBJECT_LAMP].FirstUse = 1;
        Objects[OBJECT_LAMP].UseCount = 1;
        Objects[OBJECT_POST].Id = TEXT_POST;
        Objects[OBJECT_POST].OwnerCell = 1;
        Objects[OBJECT_POST].Anchor = OBJECT_POST;
        Objects[OBJECT_POST].FirstReference = 2;
        Objects[OBJECT_POST].FirstUse = 2;
        Objects[OBJECT_SKY].Id = TEXT_SKY;
        Objects[OBJECT_SKY].Residency = WorldCellResidency::WorldWide;
        Objects[OBJECT_SKY].Anchor = OBJECT_SKY;
        Objects[OBJECT_SKY].FirstReference = 2;
        Objects[OBJECT_SKY].FirstUse = 2;
        Objects[OBJECT_SKY].UseCount = 1;

        Entries.Add({ .Object = OBJECT_BRIDGE, .Flags = format::ENTRY_OWNED | format::ENTRY_INTERSECTS });
        Entries.Add({ .Object = OBJECT_BRIDGE, .Flags = format::ENTRY_INTERSECTS });
        Entries.Add({ .Object = OBJECT_LAMP, .Flags = format::ENTRY_OWNED });
        Entries.Add({ .Object = OBJECT_POST, .Flags = format::ENTRY_OWNED | format::ENTRY_REQUIRED });

        References.Add(
        {
            .Relation = TEXT_PARENT,
            .Target = TEXT_POST,
            .Kind = WorldCellReferenceKind::Required,
            .Object = OBJECT_POST,
        });
        References.Add(
        {
            .Relation = TEXT_PARENT,
            .Target = TEXT_THEME,
            .Kind = WorldCellReferenceKind::External,
            .Object = format::NO_INDEX,
        });

        Dependencies.Add({ .Id = TEXT_MESH_A, .Kind = TEXT_MESH, .Bytes = 100, .Key = {} });
        Dependencies.Add({ .Id = TEXT_MESH_B, .Kind = TEXT_MESH, .Bytes = 7, .Key = {} });
        ObjectUses.Add({ .Dependency = 0, .Level = WorldCellDependencyLevel::Required });
        ObjectUses.Add({ .Dependency = 1, .Level = WorldCellDependencyLevel::Optional });
        ObjectUses.Add({ .Dependency = 1, .Level = WorldCellDependencyLevel::Required });
        CellUses.Add({ .Dependency = 0, .Level = WorldCellDependencyLevel::Required });
        CellUses.Add({ .Dependency = 0, .Level = WorldCellDependencyLevel::Required });
        CellUses.Add({ .Dependency = 1, .Level = WorldCellDependencyLevel::Optional });
    }

    [[nodiscard]] WorldCellStatus Write(ManifestBytes& outBytes, WorldCellDiagnostic& outDiagnostic) const
    {
        cells::WorldCellManifestDescription description;
        description.GeneratorVersion = GeneratorVersion;
        description.Partition = Partition;
        description.WorldId = WorldId;
        description.Strings = Strings.AsView();
        description.Cells = Cells.AsView();
        description.Objects = Objects.AsView();
        description.Entries = Entries.AsView();
        description.References = References.AsView();
        description.Dependencies = Dependencies.AsView();
        description.ObjectUses = ObjectUses.AsView();
        description.CellUses = CellUses.AsView();
        return cells::WriteWorldCellManifest(description, outBytes, outDiagnostic);
    }
    [[nodiscard]] ManifestBytes Write() const
    {
        ManifestBytes bytes;
        WorldCellDiagnostic diagnostic;
        REQUIRE(Write(bytes, diagnostic) == WorldCellStatus::Ok);
        return bytes;
    }
    /// The rule a broken fixture violates. The output must stay untouched.
    [[nodiscard]] WorldCellIssue GetIssue() const
    {
        ManifestBytes bytes;
        WorldCellDiagnostic diagnostic;
        const WorldCellStatus status = Write(bytes, diagnostic);
        CHECK(status == WorldCellStatus::Malformed);
        CHECK(diagnostic.Status == status);
        CHECK(bytes.IsEmpty() == true);
        return diagnostic.Issue;
    }
};

WorldCellStatus Read(const ManifestBytes& bytes, WorldCellManifestView& outView, WorldCellDiagnostic& outDiagnostic)
{
    return cells::ReadWorldCellManifest(bytes.AsView(), format::MAX_MANIFEST_BYTES, outView, outDiagnostic);
}
} // namespace

TEST_CASE("A cell manifest reads back what was written", "[world-cells][manifest]")
{
    const ManifestBytes bytes = Fixture{}.Write();
    WorldCellManifestView view;
    WorldCellDiagnostic diagnostic;
    REQUIRE(Read(bytes, view, diagnostic) == WorldCellStatus::Ok);
    CHECK(view.GetCellCount() == 2);
    CHECK(view.GetObjectCount() == 4);
    CHECK(view.GetString(TEXT_POST) == "post");
    CHECK(view.GetString(view.GetStringCount()).empty() == true);

    usize index = 0;
    REQUIRE(view.TryFindCell({ .X = 0, .Z = 0 }, index) == WorldCellStatus::Ok);
    cells::WorldCell cell;
    REQUIRE(view.TryGetCell(index, cell) == WorldCellStatus::Ok);
    CHECK(cell.RequiredBytes == 100);
    CHECK(cell.OptionalBytes == 7);
    CHECK(cell.Bounds.MaximumX == CELL_SIZE);
    CHECK(view.TryFindCell({ .X = 1, .Z = 0 }, index) == WorldCellStatus::NotFound);

    REQUIRE(view.TryFindObject("lamp", index) == WorldCellStatus::Ok);
    cells::WorldCellObject lamp;
    REQUIRE(view.TryGetObject(index, lamp) == WorldCellStatus::Ok);
    CHECK(lamp.Anchor == OBJECT_POST);
    CHECK(view.TryFindObject("lam", index) == WorldCellStatus::NotFound);
    CHECK(view.GetHeader().AlwaysLoadedRequiredBytes == 7);
    cells::WorldCellEntry entry;
    CHECK(view.TryGetEntry(view.GetEntryCount(), entry) == WorldCellStatus::InvalidHandle);
}

TEST_CASE("An empty view refuses every lookup", "[world-cells][manifest]")
{
    const WorldCellManifestView view;
    usize index = 3;
    cells::WorldCell cell;
    CHECK(view.IsValid() == false);
    CHECK(view.TryGetCell(0, cell) == WorldCellStatus::InvalidHandle);
    CHECK(view.TryFindCell({}, index) == WorldCellStatus::InvalidHandle);
    CHECK(view.TryFindObject("post", index) == WorldCellStatus::InvalidHandle);
    CHECK(index == 3);
    CHECK(view.GetHeader().GeneratorVersion == 0);
}

TEST_CASE("Damage anywhere in a manifest is rejected and keeps the previous view", "[world-cells][manifest]")
{
    const ManifestBytes bytes = Fixture{}.Write();
    for (usize i = 0; i < bytes.GetSize(); ++i)
    {
        ManifestBytes damaged = bytes;
        damaged[i] = static_cast<uint8>(damaged[i] ^ 1U);
        WorldCellManifestView view;
        WorldCellDiagnostic diagnostic;
        INFO("byte " << i);
        REQUIRE(Read(damaged, view, diagnostic) != WorldCellStatus::Ok);
        REQUIRE(diagnostic.Issue != WorldCellIssue::None);
        REQUIRE(view.IsValid() == false);
    }
    for (usize size = 0; size < bytes.GetSize(); ++size)
    {
        ManifestBytes truncated = bytes;
        truncated.Resize(size);
        WorldCellManifestView view;
        WorldCellDiagnostic diagnostic;
        REQUIRE(Read(truncated, view, diagnostic) == WorldCellStatus::Malformed);
        REQUIRE(diagnostic.Issue == WorldCellIssue::Size);
    }
}

TEST_CASE("The reader applies the caller's byte ceiling and the format version", "[world-cells][manifest]")
{
    ManifestBytes bytes = Fixture{}.Write();
    WorldCellManifestView view;
    WorldCellDiagnostic diagnostic;
    CHECK(cells::ReadWorldCellManifest(bytes.AsView(), bytes.GetSize() - 1, view, diagnostic) ==
          WorldCellStatus::LimitExceeded);
    CHECK(cells::ReadWorldCellManifest(bytes.AsView(), format::MAX_MANIFEST_BYTES + 1, view, diagnostic) ==
          WorldCellStatus::InvalidArgument);
    bytes[format::FORMAT_VERSION_OFFSET] = 2;
    CHECK(Read(bytes, view, diagnostic) == WorldCellStatus::UnsupportedVersion);
    bytes = Fixture{}.Write();
    bytes.Add(0);
    CHECK(Read(bytes, view, diagnostic) == WorldCellStatus::Malformed);
}

TEST_CASE("Header and string rules are checked", "[world-cells][manifest]")
{
    Fixture fixture;
    fixture.GeneratorVersion = 0;
    CHECK(fixture.GetIssue() == WorldCellIssue::GeneratorVersion);
    fixture = {};
    fixture.Partition.Kind = 0;
    CHECK(fixture.GetIssue() == WorldCellIssue::Partition);
    fixture = {};
    fixture.Partition.Parameters[1] = std::numeric_limits<ludus::foundation::float64>::infinity();
    CHECK(fixture.GetIssue() == WorldCellIssue::Partition);
    fixture = {};
    fixture.WorldId = format::NO_INDEX;
    CHECK(fixture.GetIssue() == WorldCellIssue::WorldId);
    fixture = {};
    fixture.Strings[TEXT_LAMP] = "bridge";
    CHECK(fixture.GetIssue() == WorldCellIssue::StringOrder);
    fixture = {};
    fixture.Strings[TEXT_BRIDGE] = "";
    CHECK(fixture.GetIssue() == WorldCellIssue::StringLength);
}

TEST_CASE("Object, reference and dependency rules are checked", "[world-cells][manifest]")
{
    Fixture fixture;
    fixture.Objects[OBJECT_LAMP].Id = TEXT_BRIDGE;
    CHECK(fixture.GetIssue() == WorldCellIssue::ObjectOrder);
    fixture = {};
    fixture.Objects[OBJECT_LAMP].Residency = static_cast<WorldCellResidency>(format::RESIDENCY_COUNT);
    CHECK(fixture.GetIssue() == WorldCellIssue::ObjectResidency);
    fixture = {};
    fixture.Objects[OBJECT_SKY].OwnerCell = 0;
    CHECK(fixture.GetIssue() == WorldCellIssue::ObjectOwner);
    fixture = {};
    fixture.Objects[OBJECT_LAMP].Anchor = OBJECT_BRIDGE;
    CHECK(fixture.GetIssue() == WorldCellIssue::ObjectAnchor);
    fixture = {};
    fixture.Objects[OBJECT_LAMP].ReferenceCount = 3;
    CHECK(fixture.GetIssue() == WorldCellIssue::ObjectReferences);
    fixture = {};
    fixture.Objects[OBJECT_SKY].UseCount = 0;
    CHECK(fixture.GetIssue() == WorldCellIssue::ObjectUses);
    fixture = {};
    fixture.Objects[OBJECT_LAMP].Minimum.Y = 1.0;
    CHECK(fixture.GetIssue() == WorldCellIssue::ObjectBounds);
    fixture = {};
    fixture.References[0].Object = OBJECT_BRIDGE;
    CHECK(fixture.GetIssue() == WorldCellIssue::ReferenceTarget);
    fixture = {};
    fixture.References[1].Object = OBJECT_BRIDGE;
    CHECK(fixture.GetIssue() == WorldCellIssue::ReferenceTarget);
    fixture = {};
    fixture.References[1] = fixture.References[0];
    CHECK(fixture.GetIssue() == WorldCellIssue::ReferenceOrder);
    fixture = {};
    fixture.References[0].Kind = static_cast<WorldCellReferenceKind>(format::REFERENCE_KIND_COUNT);
    CHECK(fixture.GetIssue() == WorldCellIssue::ReferenceKind);
    fixture = {};
    fixture.Objects[OBJECT_LAMP].Residency = WorldCellResidency::Pinned;
    fixture.Objects[OBJECT_LAMP].OwnerCell = format::NO_INDEX;
    fixture.Objects[OBJECT_LAMP].Anchor = OBJECT_LAMP;
    CHECK(fixture.GetIssue() == WorldCellIssue::ReferenceResidency);
    fixture = {};
    fixture.Dependencies[1].Id = TEXT_MESH_A;
    CHECK(fixture.GetIssue() == WorldCellIssue::DependencyOrder);
    fixture = {};
    fixture.Dependencies[1].Kind = format::NO_INDEX;
    CHECK(fixture.GetIssue() == WorldCellIssue::DependencyKind);
    fixture = {};
    fixture.ObjectUses[0].Dependency = 2;
    CHECK(fixture.GetIssue() == WorldCellIssue::ObjectUseDependency);
    fixture = {};
    fixture.ObjectUses[0].Level = static_cast<WorldCellDependencyLevel>(format::LEVEL_COUNT);
    CHECK(fixture.GetIssue() == WorldCellIssue::ObjectUseLevel);
}

TEST_CASE("Cell rules guarantee a complete activation set", "[world-cells][manifest]")
{
    Fixture fixture;
    fixture.Cells[1].Address = fixture.Cells[0].Address;
    CHECK(fixture.GetIssue() == WorldCellIssue::CellOrder);
    fixture = {};
    fixture.Cells[0].Bounds.MaximumX = -CELL_SIZE;
    CHECK(fixture.GetIssue() == WorldCellIssue::CellBounds);
    fixture = {};
    fixture.Cells[1].FirstEntry = 0;
    CHECK(fixture.GetIssue() == WorldCellIssue::CellEntries);
    fixture = {};
    fixture.Cells[1].UseCount = 1;
    CHECK(fixture.GetIssue() == WorldCellIssue::CellDependencies);
    fixture = {};
    fixture.Entries[2].Object = OBJECT_BRIDGE;
    CHECK(fixture.GetIssue() == WorldCellIssue::EntryOrder);
    fixture = {};
    fixture.Entries[3].Object = OBJECT_SKY;
    CHECK(fixture.GetIssue() == WorldCellIssue::EntryObject);
    fixture = {};
    fixture.Entries[1].Flags = 0;
    CHECK(fixture.GetIssue() == WorldCellIssue::EntryFlags);
    // Two owners would activate the bridge twice.
    fixture = {};
    fixture.Entries[1].Flags |= format::ENTRY_OWNED;
    CHECK(fixture.GetIssue() == WorldCellIssue::EntryOwner);
    // The cell lists the lamp without the post it requires.
    fixture = {};
    fixture.Entries.RemoveLast();
    fixture.Cells[1].EntryCount = 2;
    CHECK(fixture.GetIssue() == WorldCellIssue::EntryClosure);
    // Nobody owns the lamp.
    fixture = {};
    fixture.Entries.RemoveAt(2);
    fixture.Cells[1].EntryCount = 2;
    CHECK(fixture.GetIssue() == WorldCellIssue::ObjectOwner);
    // Waiting for less than an object requires is as wrong as omitting it.
    fixture = {};
    fixture.CellUses[0].Level = WorldCellDependencyLevel::Optional;
    CHECK(fixture.GetIssue() == WorldCellIssue::CellDependencies);
    fixture = {};
    fixture.CellUses[2].Dependency = 0;
    CHECK(fixture.GetIssue() == WorldCellIssue::CellUseDependency);
    fixture = {};
    fixture.CellUses[2].Level = static_cast<WorldCellDependencyLevel>(format::LEVEL_COUNT);
    CHECK(fixture.GetIssue() == WorldCellIssue::CellUseLevel);
}

TEST_CASE("A level whose low byte is valid is still rejected", "[world-cells][manifest]")
{
    // A narrower enum would drop the high bytes and read this as Required.
    constexpr uint32 WRAPPING_LEVEL = 0x100;
    Fixture fixture;
    fixture.ObjectUses[0].Level = static_cast<WorldCellDependencyLevel>(WRAPPING_LEVEL);
    ManifestBytes bytes;
    WorldCellDiagnostic diagnostic;
    CHECK(fixture.Write(bytes, diagnostic) != WorldCellStatus::Ok);
}

TEST_CASE("Byte totals that overflow are rejected", "[world-cells][manifest]")
{
    Fixture fixture;
    fixture.Dependencies[1].Bytes = ~ludus::foundation::uint64{0};
    fixture.CellUses[2].Level = WorldCellDependencyLevel::Required;
    ManifestBytes bytes;
    WorldCellDiagnostic diagnostic;
    CHECK(fixture.Write(bytes, diagnostic) == WorldCellStatus::LimitExceeded);
    CHECK(diagnostic.Issue == WorldCellIssue::CellBytes);
    CHECK(diagnostic.Index == 1);
}

TEST_CASE("Comparison reports added, removed and changed cells", "[world-cells][manifest]")
{
    const Fixture fixture;
    const ManifestBytes base = fixture.Write();
    WorldCellManifestView baseView;
    WorldCellDiagnostic diagnostic;
    REQUIRE(Read(base, baseView, diagnostic) == WorldCellStatus::Ok);

    cells::WorldCellComparison comparison;
    CHECK(cells::CompareWorldCellManifests(baseView, {}, comparison) == WorldCellStatus::InvalidHandle);
    REQUIRE(cells::CompareWorldCellManifests({}, baseView, comparison) == WorldCellStatus::Ok);
    CHECK(comparison.Changes.GetSize() == 2);
    CHECK(comparison.Changes[0].Kind == cells::WorldCellChangeKind::Added);
    CHECK(comparison.IsAlwaysLoadedChanged == true);

    REQUIRE(cells::CompareWorldCellManifests(baseView, baseView, comparison) == WorldCellStatus::Ok);
    CHECK(comparison.Changes.IsEmpty() == true);
    CHECK(comparison.UnchangedCells == 2);
    CHECK(comparison.IsAlwaysLoadedChanged == false);

    Fixture moved;
    moved.Cells[1].Address.X = 4;
    moved.Dependencies[0].Key.Data[0] = 1;
    const ManifestBytes next = moved.Write();
    WorldCellManifestView nextView;
    REQUIRE(Read(next, nextView, diagnostic) == WorldCellStatus::Ok);
    REQUIRE(cells::CompareWorldCellManifests(baseView, nextView, comparison) == WorldCellStatus::Ok);
    REQUIRE(comparison.Changes.GetSize() == 3);
    // The west cell depends on the artifact whose key changed.
    CHECK(comparison.Changes[0].Kind == cells::WorldCellChangeKind::Changed);
    CHECK(comparison.Changes[1].Kind == cells::WorldCellChangeKind::Removed);
    CHECK(comparison.Changes[2].Kind == cells::WorldCellChangeKind::Added);
    CHECK(comparison.Changes[2].Address == cells::WorldCellAddress{ .X = 4, .Z = 0 });
}
