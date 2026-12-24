// Installed-SDK evidence for World cells: the installed Ludus::WorldCells writes a manifest across the X = 0 seam,
// reads it back, finds a cell by its signed address and names the one cell that an edit changed. See
// docs/architecture/world-partition.md#cooked-cell-manifest.
#include <ludus/content/world_cells/world_cells.h>

#include <string_view>

namespace
{
namespace cells = ludus::content::world_cells;
namespace format = ludus::content::world_cell_format;
using namespace ludus::foundation;

constexpr usize MANIFEST_LIMIT_BYTES = 64 * 1024;
constexpr float64 CELL_METRES = 128;

/// Two cells that each own one object; the seed stands for the second object's authored state.
bool TryWriteManifest(uint8 seed, Array<uint8>& outBytes)
{
    constexpr std::string_view STRINGS[] = {"east", "west", "world"};
    cells::WorldCell records[2];
    cells::WorldCellObject objects[2];
    cells::WorldCellEntry entries[2];
    for (uint32 i = 0; i < 2; ++i)
    {
        const float64 minimumX = i == 0 ? -CELL_METRES : 0;
        records[i].Address = { .X = static_cast<int32>(i) - 1, .Z = 0 };
        records[i].Bounds =
        {
            .MinimumX = minimumX,
            .MinimumZ = 0,
            .MaximumX = minimumX + CELL_METRES,
            .MaximumZ = CELL_METRES,
        };
        records[i].FirstEntry = i;
        records[i].EntryCount = 1;
        // Objects follow their IDs, so "east" of cell 0 is object 0 and "west" of cell -1 is object 1.
        const uint32 object = 1 - i;
        entries[i] = { .Object = object, .Flags = format::ENTRY_OWNED | format::ENTRY_INTERSECTS };
        objects[object].Id = object;
        objects[object].OwnerCell = i;
        objects[object].Anchor = object;
        objects[object].Pivot = {minimumX + 1, 0, 1};
        objects[object].Minimum = objects[object].Pivot;
        objects[object].Maximum = objects[object].Pivot;
    }
    objects[1].SourceDigest.Data[0] = seed;
    cells::WorldCellManifestDescription description;
    description.GeneratorVersion = 1;
    description.Partition = { .Kind = format::PARTITION_REGULAR_GRID, .Version = 1, .Parameters = {} };
    description.WorldId = 2;
    description.Strings = {STRINGS, sizeof(STRINGS) / sizeof(STRINGS[0])};
    description.Cells = {records, 2};
    description.Objects = {objects, 2};
    description.Entries = {entries, 2};
    cells::WorldCellDiagnostic diagnostic;
    return cells::WriteWorldCellManifest(description, outBytes, diagnostic) == cells::WorldCellStatus::Ok;
}
} // namespace

bool ExerciseInstalledWorldCells() noexcept
{
    Array<uint8> previousBytes;
    Array<uint8> nextBytes;
    cells::WorldCellManifestView previous;
    cells::WorldCellManifestView next;
    cells::WorldCellDiagnostic diagnostic;
    if (TryWriteManifest(0, previousBytes) == false || TryWriteManifest(1, nextBytes) == false ||
        cells::ReadWorldCellManifest(previousBytes.AsView(), MANIFEST_LIMIT_BYTES, previous, diagnostic) !=
            cells::WorldCellStatus::Ok ||
        cells::ReadWorldCellManifest(nextBytes.AsView(), MANIFEST_LIMIT_BYTES, next, diagnostic) !=
            cells::WorldCellStatus::Ok)
    {
        return false;
    }
    usize west = 0;
    cells::WorldCellComparison comparison;
    return next.TryFindCell({ .X = -1, .Z = 0 }, west) == cells::WorldCellStatus::Ok && west == 0 &&
           cells::CompareWorldCellManifests(previous, next, comparison) == cells::WorldCellStatus::Ok &&
           comparison.Changes.GetSize() == 1 && comparison.UnchangedCells == 1 &&
           comparison.Changes[0].Address == cells::WorldCellAddress{ .X = -1, .Z = 0 };
}
