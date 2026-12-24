#include "internal/world_cell_manifest_access.h"

namespace ludus::content::world_cells
{
WorldCellStatus CompareWorldCellManifests(const WorldCellManifestView& previous,
                                          const WorldCellManifestView& next,
                                          WorldCellComparison& outComparison) noexcept
{
    if (next.IsValid() == false)
    {
        return WorldCellStatus::InvalidHandle;
    }
    WorldCellComparison comparison;
    usize previousIndex = 0;
    usize nextIndex = 0;
    // Both tables are ordered by address, so one merge visits every cell once.
    while (previousIndex < previous.GetCellCount() || nextIndex < next.GetCellCount())
    {
        const bool hasPrevious = previousIndex < previous.GetCellCount();
        const bool hasNext = nextIndex < next.GetCellCount();
        const WorldCell before = hasPrevious == true ? GetCell(previous, previousIndex) : WorldCell{};
        const WorldCell after = hasNext == true ? GetCell(next, nextIndex) : WorldCell{};
        const bool isRemoved =
            hasNext == false || (hasPrevious == true && IsAddressBefore(before.Address, after.Address) == true);
        const bool isAdded =
            hasPrevious == false || (hasNext == true && IsAddressBefore(after.Address, before.Address) == true);
        previousIndex += isAdded == true ? 0 : 1;
        nextIndex += isRemoved == true ? 0 : 1;
        if (isRemoved == false && isAdded == false && before.Identity == after.Identity)
        {
            ++comparison.UnchangedCells;
            continue;
        }
        const WorldCellChange change =
        {
            .Address = isRemoved == true ? before.Address : after.Address,
            .Kind = isRemoved == true ? WorldCellChangeKind::Removed
                    : isAdded == true ? WorldCellChangeKind::Added
                                      : WorldCellChangeKind::Changed,
        };
        if (comparison.Changes.TryAdd(change) == false)
        {
            return WorldCellStatus::OutOfMemory;
        }
    }
    comparison.IsAlwaysLoadedChanged =
        previous.GetHeader().AlwaysLoadedIdentity != next.GetHeader().AlwaysLoadedIdentity;
    outComparison = Move(comparison);
    return WorldCellStatus::Ok;
}
} // namespace ludus::content::world_cells
