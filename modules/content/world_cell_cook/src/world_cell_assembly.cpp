#include "internal/world_cell_assembly.h"

#include <ludus/foundation/containers/sort.hpp>

namespace ludus::content::world_cell_cook
{
namespace format = world_cell_format;

using world_cells::IsAddressBefore;
using world_cells::WorldCell;
using world_cells::WorldCellAddress;
using world_cells::WorldCellDependency;
using world_cells::WorldCellDependencyUse;
using world_cells::WorldCellEntry;
using world_cells::WorldCellManifestDescription;
using world_cells::WorldCellObject;
using world_cells::WorldCellReference;
using world_cells::WorldCellReferenceKind;
using world_cells::WorldCellResidency;

namespace
{
/// Most memberships collected before equal ones merge; bounds temporary cook memory.
constexpr usize MAX_COLLECTED_MEMBERSHIPS = usize{format::MAX_ENTRIES} * 2;

/// One reason an object belongs to a cell. Equal (cell, object) pairs merge their flags.
struct CellMembership final
{
    WorldCellAddress Address{};
    uint32 Object = 0;
    uint32 Flags = 0;
};

/// Owned tables of a manifest description.
struct ManifestTables final
{
    foundation::Array<std::string_view> Strings;
    foundation::Array<WorldCell> Cells;
    foundation::Array<WorldCellObject> Objects;
    foundation::Array<WorldCellEntry> Entries;
    foundation::Array<WorldCellReference> References;
    foundation::Array<WorldCellDependency> Dependencies;
    foundation::Array<WorldCellDependencyUse> ObjectUses;
    foundation::Array<WorldCellDependencyUse> CellUses;
};

WorldCellCookStatus ReportLimit(world_cells::WorldCellIssue issue, WorldCellCookReport& inoutReport) noexcept
{
    inoutReport.Diagnostic = { .Status = world_cells::WorldCellStatus::LimitExceeded, .Issue = issue };
    return WorldCellCookStatus::LimitExceeded;
}

/// Lists an object and everything it requires that lives in cells.
class ActivationCollector final
{
public:
    ActivationCollector(const ResolvedWorld& world, const GroupPlan& plan) noexcept : mWorld(world), mPlan(plan) {}

    [[nodiscard]] bool TryPrepare() noexcept
    {
        return mVisitors.TryResize(mWorld.Objects.GetSize(), format::NO_INDEX) == true;
    }

    /// @param object Cell object; each object may be collected once.
    /// @return False when memory ran out.
    [[nodiscard]] bool TryCollect(uint32 object) noexcept
    {
        mActivated.Clear();
        if (tryVisit(object, object) == false)
        {
            return false;
        }
        for (usize next = 0; next < mActivated.GetSize(); ++next)
        {
            const RecordRun run = mWorld.Objects[mActivated[next]].References;
            for (usize i = run.First; i < run.First + run.Count; ++i)
            {
                const ResolvedReference& reference = mWorld.References[i];
                if (reference.Kind == WorldCellReferenceKind::Required &&
                    mPlan.Residencies[reference.Object] == WorldCellResidency::Cell &&
                    tryVisit(reference.Object, object) == false)
                {
                    return false;
                }
            }
        }
        return true;
    }

    /// The last collected object, then its requirements.
    [[nodiscard]] const foundation::Array<uint32>& GetActivated() const noexcept
    {
        return mActivated;
    }

private:
    [[nodiscard]] bool tryVisit(uint32 object, uint32 visitor) noexcept
    {
        if (mVisitors[object] == visitor)
        {
            return true;
        }
        mVisitors[object] = visitor;
        return mActivated.TryAdd(object);
    }

    const ResolvedWorld& mWorld;
    const GroupPlan& mPlan;
    /// Last object whose collection reached each object.
    foundation::Array<uint32> mVisitors;
    foundation::Array<uint32> mActivated;
};

/// Finds which cells hold every member of a group, and why.
WorldCellCookStatus CollectGroupMemberships(const WorldCellCookInput& input,
                                            const ResolvedWorld& world,
                                            const GroupPlan& plan,
                                            const DependencyGroup& group,
                                            const WorldCellPartition& partition,
                                            const WorldCellCookSettings& settings,
                                            ActivationCollector& inoutCollector,
                                            foundation::Array<CellMembership>& inoutMemberships,
                                            WorldCellCookReport& inoutReport) noexcept
{
    foundation::Array<WorldCellAddress> cells;
    for (usize i = 0; i < group.Members.Count; ++i)
    {
        const uint32 object = plan.Members[group.Members.First + i];
        uint64 cellCount = 0;
        const WorldCellPartitionStatus status =
            partition.TryCollect(GetRectangle(input.Objects[world.Objects[object].Input]),
                                 settings.MaximumGroupCells,
                                 cellCount,
                                 cells);
        if (status != WorldCellPartitionStatus::Ok)
        {
            return GetCookStatus(status);
        }
        // A member's rectangle lies inside the group's, which fits the settings.
        if (cellCount > settings.MaximumGroupCells || cells.GetSize() != cellCount)
        {
            return WorldCellCookStatus::InvalidArgument;
        }
        if (inoutCollector.TryCollect(object) == false)
        {
            return WorldCellCookStatus::OutOfMemory;
        }
        const foundation::Array<uint32>& activated = inoutCollector.GetActivated();
        if (activated.GetSize() > (MAX_COLLECTED_MEMBERSHIPS - inoutMemberships.GetSize()) / (cells.GetSize() + 1))
        {
            return ReportLimit(world_cells::WorldCellIssue::Count, inoutReport);
        }
        for (usize cell = 0; cell <= cells.GetSize(); ++cell)
        {
            const bool isOwner = cell == cells.GetSize();
            const WorldCellAddress address = isOwner == true ? group.Owner : cells[cell];
            for (usize j = 0; j < activated.GetSize(); ++j)
            {
                const uint32 flags = j > 0             ? format::ENTRY_REQUIRED
                                     : isOwner == true ? format::ENTRY_OWNED
                                                       : format::ENTRY_INTERSECTS;
                if (inoutMemberships.TryAdd({ .Address = address, .Object = activated[j], .Flags = flags }) == false)
                {
                    return WorldCellCookStatus::OutOfMemory;
                }
            }
        }
    }
    return WorldCellCookStatus::Ok;
}

/// Merges memberships into cells and entries, and sets every cell object's owner.
WorldCellCookStatus BuildCells(foundation::Array<CellMembership>& inoutMemberships,
                               const WorldCellPartition& partition,
                               ManifestTables& inoutTables) noexcept
{
    foundation::Sort(inoutMemberships.GetData(),
                     inoutMemberships.GetSize(),
                     [](const CellMembership& left, const CellMembership& right) noexcept {
                         return left.Address == right.Address ? left.Object < right.Object
                                                              : IsAddressBefore(left.Address, right.Address);
                     });
    for (const CellMembership& membership : inoutMemberships)
    {
        if (inoutTables.Cells.IsEmpty() == true || (inoutTables.Cells.GetLast().Address == membership.Address) == false)
        {
            WorldCell cell;
            cell.Address = membership.Address;
            cell.FirstEntry = static_cast<uint32>(inoutTables.Entries.GetSize());
            const WorldCellPartitionStatus status = partition.TryGetBounds(cell.Address, cell.Bounds);
            if (status != WorldCellPartitionStatus::Ok)
            {
                return GetCookStatus(status);
            }
            if (inoutTables.Cells.TryAdd(cell) == false)
            {
                return WorldCellCookStatus::OutOfMemory;
            }
        }
        WorldCell& cell = inoutTables.Cells.GetLast();
        if (cell.EntryCount > 0 && inoutTables.Entries.GetLast().Object == membership.Object)
        {
            inoutTables.Entries.GetLast().Flags |= membership.Flags;
        }
        else
        {
            if (inoutTables.Entries.TryAdd({ .Object = membership.Object, .Flags = membership.Flags }) == false)
            {
                return WorldCellCookStatus::OutOfMemory;
            }
            ++cell.EntryCount;
        }
        if ((membership.Flags & format::ENTRY_OWNED) != 0)
        {
            inoutTables.Objects[membership.Object].OwnerCell = static_cast<uint32>(inoutTables.Cells.GetSize() - 1);
        }
    }
    return WorldCellCookStatus::Ok;
}

/// Unites the dependency uses of every cell's entries at their strongest level.
WorldCellCookStatus BuildCellUses(ManifestTables& inoutTables, WorldCellCookReport& inoutReport) noexcept
{
    foundation::Array<WorldCellDependencyUse> uses;
    for (WorldCell& cell : inoutTables.Cells)
    {
        uses.Clear();
        for (usize i = 0; i < cell.EntryCount; ++i)
        {
            const WorldCellObject& object = inoutTables.Objects[inoutTables.Entries[cell.FirstEntry + i].Object];
            const foundation::BorrowedView<const WorldCellDependencyUse> run{
                object.UseCount == 0 ? nullptr : inoutTables.ObjectUses.GetData() + object.FirstUse,
                object.UseCount};
            if (uses.TryAddRange(run) == false)
            {
                return WorldCellCookStatus::OutOfMemory;
            }
        }
        // Required sorts before Optional, so the first use of a dependency is its strongest.
        foundation::Sort(uses.GetData(),
                         uses.GetSize(),
                         [](const WorldCellDependencyUse& left, const WorldCellDependencyUse& right) noexcept {
                             return left.Dependency != right.Dependency ? left.Dependency < right.Dependency
                                                                        : left.Level < right.Level;
                         });
        cell.FirstUse = static_cast<uint32>(inoutTables.CellUses.GetSize());
        for (const WorldCellDependencyUse& use : uses)
        {
            if (cell.UseCount > 0 && inoutTables.CellUses.GetLast().Dependency == use.Dependency)
            {
                continue;
            }
            if (inoutTables.CellUses.GetSize() >= format::MAX_DEPENDENCY_USES)
            {
                return ReportLimit(world_cells::WorldCellIssue::Count, inoutReport);
            }
            if (inoutTables.CellUses.TryAdd(use) == false)
            {
                return WorldCellCookStatus::OutOfMemory;
            }
            ++cell.UseCount;
        }
    }
    return WorldCellCookStatus::Ok;
}

/// Orders the used assets by ID and maps input assets to them.
bool TryBuildDependencyOrder(const WorldCellCookInput& input,
                             const ResolvedWorld& world,
                             foundation::Array<uint32>& outOrder,
                             foundation::Array<uint32>& outIndices) noexcept
{
    if (outIndices.TryResize(input.Assets.GetSize(), format::NO_INDEX) == false)
    {
        return false;
    }
    for (const ResolvedUse& use : world.Uses)
    {
        if (outIndices[use.Asset] == format::NO_INDEX)
        {
            outIndices[use.Asset] = 0;
            if (outOrder.TryAdd(use.Asset) == false)
            {
                return false;
            }
        }
    }
    foundation::Sort(outOrder.GetData(), outOrder.GetSize(), [&input](uint32 left, uint32 right) noexcept {
        return input.Assets[left].Id < input.Assets[right].Id;
    });
    for (usize i = 0; i < outOrder.GetSize(); ++i)
    {
        outIndices[outOrder[i]] = static_cast<uint32>(i);
    }
    return true;
}

/// Collects every string once, in byte order.
bool TryBuildStrings(const WorldCellCookInput& input,
                     const ResolvedWorld& world,
                     const foundation::Array<uint32>& dependencyOrder,
                     foundation::Array<std::string_view>& outStrings) noexcept
{
    foundation::Array<std::string_view> strings;
    if (strings.TryAdd(input.WorldId) == false)
    {
        return false;
    }
    for (const ResolvedObject& object : world.Objects)
    {
        if (strings.TryAdd(input.Objects[object.Input].Id) == false)
        {
            return false;
        }
    }
    for (const ResolvedReference& reference : world.References)
    {
        if (strings.TryAdd(reference.Relation) == false || strings.TryAdd(reference.Target) == false)
        {
            return false;
        }
    }
    for (const uint32 asset : dependencyOrder)
    {
        if (strings.TryAdd(input.Assets[asset].Id) == false || strings.TryAdd(input.Assets[asset].Kind) == false)
        {
            return false;
        }
    }
    foundation::Sort(strings.GetData(), strings.GetSize(), [](std::string_view left, std::string_view right) noexcept {
        return left < right;
    });
    for (const std::string_view value : strings)
    {
        if ((outStrings.IsEmpty() == true || outStrings.GetLast() != value) && outStrings.TryAdd(value) == false)
        {
            return false;
        }
    }
    return true;
}

/// @pre `value` was passed to TryBuildStrings.
uint32 FindString(const foundation::Array<std::string_view>& strings, std::string_view value) noexcept
{
    usize low = 0;
    usize high = strings.GetSize();
    while (low < high)
    {
        const usize middle = low + (high - low) / 2;
        if (strings[middle] < value)
        {
            low = middle + 1;
        }
        else
        {
            high = middle;
        }
    }
    LUDUS_ASSERT(low < strings.GetSize() && strings[low] == value);
    return static_cast<uint32>(low);
}

/// Adding positive zero turns negative zero into positive zero, which has one encoding.
math::Vector3d NormalizeZeros(const math::Vector3d& value) noexcept
{
    return math::Vector3d{value.X + 0.0, value.Y + 0.0, value.Z + 0.0};
}

/// Fills strings, objects, references, dependencies and object uses. Owner cells follow in BuildCells.
bool TryBuildObjects(const WorldCellCookInput& input,
                     const ResolvedWorld& world,
                     const GroupPlan& plan,
                     ManifestTables& outTables) noexcept
{
    foundation::Array<uint32> dependencyOrder;
    foundation::Array<uint32> dependencyIndices;
    if (TryBuildDependencyOrder(input, world, dependencyOrder, dependencyIndices) == false ||
        TryBuildStrings(input, world, dependencyOrder, outTables.Strings) == false ||
        outTables.Objects.TryResize(world.Objects.GetSize()) == false ||
        outTables.References.TryResize(world.References.GetSize()) == false ||
        outTables.ObjectUses.TryResize(world.Uses.GetSize()) == false ||
        outTables.Dependencies.TryResize(dependencyOrder.GetSize()) == false)
    {
        return false;
    }
    for (usize i = 0; i < world.Objects.GetSize(); ++i)
    {
        const ResolvedObject& source = world.Objects[i];
        const WorldCellObjectInput& authored = input.Objects[source.Input];
        WorldCellObject& object = outTables.Objects[i];
        object.Id = FindString(outTables.Strings, authored.Id);
        object.Residency = plan.Residencies[i];
        object.Anchor = plan.Anchors[i];
        object.FirstReference = static_cast<uint32>(source.References.First);
        object.ReferenceCount = static_cast<uint32>(source.References.Count);
        object.FirstUse = static_cast<uint32>(source.Uses.First);
        object.UseCount = static_cast<uint32>(source.Uses.Count);
        object.Pivot = NormalizeZeros(authored.Pivot);
        object.Minimum = NormalizeZeros(authored.Minimum);
        object.Maximum = NormalizeZeros(authored.Maximum);
        object.SourceDigest = authored.SourceDigest;
    }
    for (usize i = 0; i < world.References.GetSize(); ++i)
    {
        const ResolvedReference& source = world.References[i];
        outTables.References[i] =
        {
            .Relation = FindString(outTables.Strings, source.Relation),
            .Target = FindString(outTables.Strings, source.Target),
            .Kind = source.Kind,
            .Object = source.Object,
        };
    }
    for (usize i = 0; i < world.Uses.GetSize(); ++i)
    {
        outTables.ObjectUses[i] =
        {
            .Dependency = dependencyIndices[world.Uses[i].Asset],
            .Level = world.Uses[i].Level,
        };
    }
    for (usize i = 0; i < dependencyOrder.GetSize(); ++i)
    {
        const WorldCellAssetInput& asset = input.Assets[dependencyOrder[i]];
        outTables.Dependencies[i] =
        {
            .Id = FindString(outTables.Strings, asset.Id),
            .Kind = FindString(outTables.Strings, asset.Kind),
            .Bytes = asset.Bytes,
            .Key = asset.Key,
        };
    }
    return true;
}

/// Identifies the authored input: World settings, then every object and used asset in ID order.
Digest
ComputeSourceDigest(const WorldCellCookInput& input, const ResolvedWorld& world, const ManifestTables& tables) noexcept
{
    Hasher hasher;
    bool isAdded = hasher.Add(input.SettingsDigest.Data);
    const auto addText = [&hasher, &isAdded](std::string_view text) noexcept {
        // A fixed-width digest of the text keeps the sequence unambiguous.
        const Digest digest = Hash({reinterpret_cast<const uint8*>(text.data()), text.size()});
        isAdded = isAdded == true && hasher.Add(digest.Data) == true;
    };
    addText(input.WorldId);
    for (const ResolvedObject& object : world.Objects)
    {
        addText(input.Objects[object.Input].Id);
        isAdded = isAdded == true && hasher.Add(input.Objects[object.Input].SourceDigest.Data) == true;
    }
    for (const WorldCellDependency& dependency : tables.Dependencies)
    {
        addText(tables.Strings[dependency.Id]);
        isAdded = isAdded == true && hasher.Add(dependency.Key.Data) == true;
    }
    // Admitted counts keep the input far below SHA-256's length limit, the only failure of Add.
    LUDUS_ASSERT(isAdded == true);
    return hasher.Finish();
}
} // namespace

WorldCellCookStatus AssembleManifest(const WorldCellCookInput& input,
                                     const ResolvedWorld& world,
                                     const GroupPlan& plan,
                                     const WorldCellPartition& partition,
                                     const WorldCellCookSettings& settings,
                                     foundation::Array<uint8>& outManifest,
                                     WorldCellCookReport& inoutReport) noexcept
{
    if (world.References.GetSize() > format::MAX_REFERENCES || world.Uses.GetSize() > format::MAX_DEPENDENCY_USES)
    {
        return ReportLimit(world_cells::WorldCellIssue::Count, inoutReport);
    }
    ManifestTables tables;
    ActivationCollector collector(world, plan);
    foundation::Array<CellMembership> memberships;
    if (TryBuildObjects(input, world, plan, tables) == false || collector.TryPrepare() == false)
    {
        return WorldCellCookStatus::OutOfMemory;
    }
    WorldCellCookStatus status = WorldCellCookStatus::Ok;
    for (const DependencyGroup& group : plan.Groups)
    {
        status = CollectGroupMemberships(input,
                                         world,
                                         plan,
                                         group,
                                         partition,
                                         settings,
                                         collector,
                                         memberships,
                                         inoutReport);
        if (status != WorldCellCookStatus::Ok)
        {
            return status;
        }
    }
    status = BuildCells(memberships, partition, tables);
    if (status == WorldCellCookStatus::Ok)
    {
        status = BuildCellUses(tables, inoutReport);
    }
    if (status != WorldCellCookStatus::Ok)
    {
        return status;
    }
    const WorldCellManifestDescription description =
    {
        .GeneratorVersion = WORLD_CELL_COOK_GENERATOR_VERSION,
        .Partition = partition.GetIdentity(),
        .WorldId = FindString(tables.Strings, input.WorldId),
        .SourceDigest = ComputeSourceDigest(input, world, tables),
        .Strings = tables.Strings.AsView(),
        .Cells = tables.Cells.AsView(),
        .Objects = tables.Objects.AsView(),
        .Entries = tables.Entries.AsView(),
        .References = tables.References.AsView(),
        .Dependencies = tables.Dependencies.AsView(),
        .ObjectUses = tables.ObjectUses.AsView(),
        .CellUses = tables.CellUses.AsView(),
    };
    switch (world_cells::WriteWorldCellManifest(description, outManifest, inoutReport.Diagnostic))
    {
        case world_cells::WorldCellStatus::Ok:
            return WorldCellCookStatus::Ok;
        case world_cells::WorldCellStatus::OutOfMemory:
            return WorldCellCookStatus::OutOfMemory;
        case world_cells::WorldCellStatus::LimitExceeded:
            return WorldCellCookStatus::LimitExceeded;
        default:
            // The tables are canonical by construction, so only the partition's identity or bounds can be wrong.
            return WorldCellCookStatus::InvalidArgument;
    }
}
} // namespace ludus::content::world_cell_cook
