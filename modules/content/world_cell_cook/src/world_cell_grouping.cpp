#include "internal/world_cell_grouping.h"

#include <ludus/foundation/base/checked_integer.hpp>
#include <ludus/foundation/containers/sort.hpp>
#include <ludus/foundation/math/scalar.hpp>

namespace ludus::content::world_cell_cook
{
using world_cells::WorldCellAddress;
using world_cells::WorldCellBounds;
using world_cells::WorldCellReferenceKind;
using world_cells::WorldCellResidency;

namespace
{
/// Rounds that pin only anchors. A longer chain of oversized groups pins every remaining member at
/// once, which keeps the repair proposal's cost bounded.
constexpr usize MAX_ANCHOR_PIN_ROUNDS = 64;

/// Visits the targets an object requires, itself excluded.
template <typename Visitor>
void VisitRequired(const ResolvedWorld& world, usize object, const Visitor& visit) noexcept
{
    const RecordRun run = world.Objects[object].References;
    for (usize i = run.First; i < run.First + run.Count; ++i)
    {
        const ResolvedReference& reference = world.References[i];
        if (reference.Kind == WorldCellReferenceKind::Required && reference.Object != object)
        {
            visit(reference.Object);
        }
    }
}

bool TryComputeResidencies(const ResolvedWorld& world,
                           const foundation::Array<WorldCellObjectScope>& scopes,
                           foundation::Array<WorldCellResidency>& outResidencies) noexcept
{
    foundation::Array<uint32> pending;
    if (outResidencies.TryResize(scopes.GetSize()) == false || pending.TryEnsureCapacity(scopes.GetSize()) == false)
    {
        return false;
    }
    for (usize i = 0; i < scopes.GetSize(); ++i)
    {
        outResidencies[i] = scopes[i] == WorldCellObjectScope::Spatial     ? WorldCellResidency::Cell
                            : scopes[i] == WorldCellObjectScope::WorldWide ? WorldCellResidency::WorldWide
                                                                           : WorldCellResidency::Pinned;
        if (outResidencies[i] != WorldCellResidency::Cell)
        {
            pending.Add(static_cast<uint32>(i));
        }
    }
    // Every object enters the queue at most once, so the reserved capacity suffices.
    for (usize next = 0; next < pending.GetSize(); ++next)
    {
        VisitRequired(world, pending[next], [&outResidencies, &pending](uint32 target) noexcept {
            if (outResidencies[target] == WorldCellResidency::Cell)
            {
                outResidencies[target] = WorldCellResidency::RequiredByAlwaysLoaded;
                pending.Add(target);
            }
        });
    }
    return true;
}

uint32 FindRoot(foundation::Array<uint32>& inoutParents, uint32 object) noexcept
{
    while (inoutParents[object] != object)
    {
        // Path halving.
        inoutParents[object] = inoutParents[inoutParents[object]];
        object = inoutParents[object];
    }
    return object;
}

/// Sets each object's anchor. Always-loaded objects are their own.
bool TryComputeAnchors(const ResolvedWorld& world,
                       const foundation::Array<WorldCellResidency>& residencies,
                       foundation::Array<uint32>& outAnchors) noexcept
{
    const usize count = world.Objects.GetSize();
    foundation::Array<uint32> parents;
    foundation::Array<uint32> anchorByRoot;
    if (parents.TryResize(count) == false || anchorByRoot.TryResize(count, world_cell_format::NO_INDEX) == false ||
        outAnchors.TryResize(count) == false)
    {
        return false;
    }
    for (usize i = 0; i < count; ++i)
    {
        parents[i] = static_cast<uint32>(i);
    }
    const auto isGrouped = [&residencies](usize object) noexcept {
        return residencies[object] == WorldCellResidency::Cell;
    };
    for (usize i = 0; i < count; ++i)
    {
        if (isGrouped(i) == true)
        {
            VisitRequired(world, i, [&parents, &isGrouped, i](uint32 target) noexcept {
                if (isGrouped(target) == true)
                {
                    const uint32 left = FindRoot(parents, static_cast<uint32>(i));
                    const uint32 right = FindRoot(parents, target);
                    // The lowest rank stays the root, so it is the fallback anchor of a cycle.
                    parents[left < right ? right : left] = left < right ? left : right;
                }
            });
        }
    }
    for (usize i = 0; i < count; ++i)
    {
        bool isAnchor = true;
        VisitRequired(world, i, [&isAnchor, &isGrouped](uint32 target) noexcept {
            isAnchor = isAnchor == true && isGrouped(target) == false;
        });
        uint32& anchor = anchorByRoot[FindRoot(parents, static_cast<uint32>(i))];
        if (isAnchor == true && anchor == world_cell_format::NO_INDEX)
        {
            anchor = static_cast<uint32>(i);
        }
    }
    for (usize i = 0; i < count; ++i)
    {
        const uint32 root = FindRoot(parents, static_cast<uint32>(i));
        const uint32 anchor = anchorByRoot[root];
        outAnchors[i] = anchor == world_cell_format::NO_INDEX ? root : anchor;
    }
    return true;
}

/// Adds up the distinct dependencies of a group's members.
bool TryComputeGroupBytes(const WorldCellCookInput& input,
                          const ResolvedWorld& world,
                          const GroupPlan& plan,
                          const DependencyGroup& group,
                          foundation::Array<uint32>& inoutScratch,
                          uint64& outBytes) noexcept
{
    inoutScratch.Clear();
    for (usize i = 0; i < group.Members.Count; ++i)
    {
        const RecordRun run = world.Objects[plan.Members[group.Members.First + i]].Uses;
        for (usize j = run.First; j < run.First + run.Count; ++j)
        {
            if (inoutScratch.TryAdd(world.Uses[j].Asset) == false)
            {
                return false;
            }
        }
    }
    foundation::Sort(inoutScratch.GetData(), inoutScratch.GetSize(), [](uint32 left, uint32 right) noexcept {
        return left < right;
    });
    uint64 bytes = 0;
    for (usize i = 0; i < inoutScratch.GetSize(); ++i)
    {
        if ((i == 0 || inoutScratch[i - 1] != inoutScratch[i]) &&
            foundation::TryAdd(bytes, input.Assets[inoutScratch[i]].Bytes, bytes) == false)
        {
            bytes = ~uint64{0};
            break;
        }
    }
    outBytes = bytes;
    return true;
}

WorldCellBounds UniteRectangles(const WorldCellBounds& left, const WorldCellBounds& right) noexcept
{
    return
    {
        .MinimumX = math::Min(left.MinimumX, right.MinimumX),
        .MinimumZ = math::Min(left.MinimumZ, right.MinimumZ),
        .MaximumX = math::Max(left.MaximumX, right.MaximumX),
        .MaximumZ = math::Max(left.MaximumZ, right.MaximumZ),
    };
}

/// Locates and measures a group whose anchor and members are set.
WorldCellCookStatus MeasureGroup(const WorldCellCookInput& input,
                                 const ResolvedWorld& world,
                                 const WorldCellPartition& partition,
                                 const GroupPlan& plan,
                                 foundation::Array<uint32>& inoutScratch,
                                 DependencyGroup& inoutGroup) noexcept
{
    // An imported mesh's pivot can lie far from its triangles. Clamping it to the bounds keeps the
    // owner among the cells the anchor touches.
    const WorldCellObjectInput& anchor = input.Objects[world.Objects[inoutGroup.Anchor].Input];
    WorldCellBounds rectangle = GetRectangle(anchor);
    WorldCellPartitionStatus status =
        partition.TryLocate(math::Clamp(anchor.Pivot.X, rectangle.MinimumX, rectangle.MaximumX),
                            math::Clamp(anchor.Pivot.Z, rectangle.MinimumZ, rectangle.MaximumZ),
                            inoutGroup.Owner);
    if (status != WorldCellPartitionStatus::Ok)
    {
        return GetCookStatus(status);
    }
    for (usize i = 0; i < inoutGroup.Members.Count; ++i)
    {
        const uint32 member = plan.Members[inoutGroup.Members.First + i];
        rectangle = UniteRectangles(rectangle, GetRectangle(input.Objects[world.Objects[member].Input]));
    }
    foundation::Array<WorldCellAddress> cells;
    status = partition.TryCollect(rectangle, 0, inoutGroup.Cells, cells);
    if (status != WorldCellPartitionStatus::Ok)
    {
        return GetCookStatus(status);
    }
    return TryComputeGroupBytes(input, world, plan, inoutGroup, inoutScratch, inoutGroup.Bytes) == true
               ? WorldCellCookStatus::Ok
               : WorldCellCookStatus::OutOfMemory;
}

bool IsOversized(const DependencyGroup& group, const WorldCellCookSettings& settings) noexcept
{
    return group.Cells > settings.MaximumGroupCells || group.Bytes > settings.MaximumGroupBytes;
}

/// Lists the oversized groups. @return False when memory ran out.
bool TryReportGroups(const ResolvedWorld& world,
                     const WorldCellCookSettings& settings,
                     const GroupPlan& plan,
                     WorldCellCookReport& inoutReport) noexcept
{
    for (const DependencyGroup& group : plan.Groups)
    {
        if (IsOversized(group, settings) == false)
        {
            continue;
        }
        const WorldCellOversizedGroup oversized =
        {
            .Anchor = world.Objects[group.Anchor].Input,
            .FirstMember = inoutReport.Members.GetSize(),
            .MemberCount = group.Members.Count,
            .Cells = group.Cells,
            .Bytes = group.Bytes,
            .HasTooManyCells = group.Cells > settings.MaximumGroupCells,
            .HasTooManyBytes = group.Bytes > settings.MaximumGroupBytes,
        };
        for (usize i = 0; i < group.Members.Count; ++i)
        {
            if (inoutReport.Members.TryAdd(world.Objects[plan.Members[group.Members.First + i]].Input) == false)
            {
                return false;
            }
        }
        if (inoutReport.Groups.TryAdd(oversized) == false)
        {
            return false;
        }
    }
    return true;
}

/// Pins the oversized groups' anchors, or every member when `shouldPinMembers`. @return Whether any was oversized.
bool PinOversized(const WorldCellCookSettings& settings,
                  const GroupPlan& plan,
                  bool shouldPinMembers,
                  foundation::Array<WorldCellObjectScope>& inoutScopes) noexcept
{
    bool isAnyOversized = false;
    for (const DependencyGroup& group : plan.Groups)
    {
        if (IsOversized(group, settings) == false)
        {
            continue;
        }
        isAnyOversized = true;
        inoutScopes[group.Anchor] = WorldCellObjectScope::Pinned;
        for (usize i = 0; shouldPinMembers == true && i < group.Members.Count; ++i)
        {
            inoutScopes[plan.Members[group.Members.First + i]] = WorldCellObjectScope::Pinned;
        }
    }
    return isAnyOversized;
}
} // namespace

WorldCellBounds GetRectangle(const WorldCellObjectInput& object) noexcept
{
    return
    {
        .MinimumX = object.Minimum.X,
        .MinimumZ = object.Minimum.Z,
        .MaximumX = object.Maximum.X,
        .MaximumZ = object.Maximum.Z,
    };
}

WorldCellCookStatus GetCookStatus(WorldCellPartitionStatus status) noexcept
{
    if (status == WorldCellPartitionStatus::Ok)
    {
        return WorldCellCookStatus::Ok;
    }
    // Objects outside the range were reported before grouping, so a later refusal is the partition's fault.
    return status == WorldCellPartitionStatus::OutOfMemory ? WorldCellCookStatus::OutOfMemory
                                                           : WorldCellCookStatus::InvalidArgument;
}

bool TryReadScopes(const WorldCellCookInput& input,
                   const ResolvedWorld& world,
                   foundation::Array<WorldCellObjectScope>& outScopes) noexcept
{
    if (outScopes.TryResize(world.Objects.GetSize()) == false)
    {
        return false;
    }
    for (usize i = 0; i < world.Objects.GetSize(); ++i)
    {
        outScopes[i] = input.Objects[world.Objects[i].Input].Scope;
    }
    return true;
}

WorldCellCookStatus PlanGroups(const WorldCellCookInput& input,
                               const ResolvedWorld& world,
                               const foundation::Array<WorldCellObjectScope>& scopes,
                               const WorldCellPartition& partition,
                               GroupPlan& outPlan) noexcept
{
    GroupPlan plan;
    if (TryComputeResidencies(world, scopes, plan.Residencies) == false ||
        TryComputeAnchors(world, plan.Residencies, plan.Anchors) == false)
    {
        return WorldCellCookStatus::OutOfMemory;
    }
    for (usize i = 0; i < plan.Residencies.GetSize(); ++i)
    {
        if (plan.Residencies[i] == WorldCellResidency::Cell && plan.Members.TryAdd(static_cast<uint32>(i)) == false)
        {
            return WorldCellCookStatus::OutOfMemory;
        }
    }
    const foundation::Array<uint32>& anchors = plan.Anchors;
    foundation::Sort(plan.Members.GetData(), plan.Members.GetSize(), [&anchors](uint32 left, uint32 right) noexcept {
        return anchors[left] != anchors[right] ? anchors[left] < anchors[right] : left < right;
    });
    foundation::Array<uint32> scratch;
    for (usize first = 0; first < plan.Members.GetSize();)
    {
        DependencyGroup group;
        group.Anchor = plan.Anchors[plan.Members[first]];
        group.Members.First = first;
        while (first < plan.Members.GetSize() && plan.Anchors[plan.Members[first]] == group.Anchor)
        {
            ++first;
        }
        group.Members.Count = first - group.Members.First;
        const WorldCellCookStatus status = MeasureGroup(input, world, partition, plan, scratch, group);
        if (status != WorldCellCookStatus::Ok)
        {
            return status;
        }
        if (plan.Groups.TryAdd(group) == false)
        {
            return WorldCellCookStatus::OutOfMemory;
        }
    }
    outPlan = Move(plan);
    return WorldCellCookStatus::Ok;
}

WorldCellCookStatus CheckGroupSizes(const WorldCellCookInput& input,
                                    const ResolvedWorld& world,
                                    const WorldCellPartition& partition,
                                    const WorldCellCookSettings& settings,
                                    const GroupPlan& plan,
                                    WorldCellCookReport& inoutReport) noexcept
{
    if (TryReportGroups(world, settings, plan, inoutReport) == false)
    {
        return WorldCellCookStatus::OutOfMemory;
    }
    if (inoutReport.Groups.IsEmpty() == true)
    {
        return WorldCellCookStatus::Ok;
    }
    foundation::Array<WorldCellObjectScope> scopes;
    if (TryReadScopes(input, world, scopes) == false)
    {
        return WorldCellCookStatus::OutOfMemory;
    }
    // Pinning an anchor frees the objects that require it, which may leave smaller oversized groups.
    // Each round pins at least one more object, so this ends.
    bool hasOversized = PinOversized(settings, plan, false, scopes);
    for (usize round = 1; hasOversized == true; ++round)
    {
        GroupPlan repaired;
        const WorldCellCookStatus status = PlanGroups(input, world, scopes, partition, repaired);
        if (status != WorldCellCookStatus::Ok)
        {
            return status;
        }
        hasOversized = PinOversized(settings, repaired, round >= MAX_ANCHOR_PIN_ROUNDS, scopes);
    }
    for (usize i = 0; i < scopes.GetSize(); ++i)
    {
        const uint32 index = world.Objects[i].Input;
        if (scopes[i] != input.Objects[index].Scope && inoutReport.SuggestedPins.TryAdd(index) == false)
        {
            return WorldCellCookStatus::OutOfMemory;
        }
    }
    return WorldCellCookStatus::OversizedGroup;
}
} // namespace ludus::content::world_cell_cook
