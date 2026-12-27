#include <ludus/content/world_cells/static_clusters.h>

#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/sort.hpp>
#include <ludus/foundation/math/scalar.hpp>

namespace ludus::content::world_cells
{
namespace
{
constexpr uint32 ADDRESS_BITS = 32;

uint64 MakeCellKey(WorldCellAddress address) noexcept
{
    constexpr uint32 SIGN = uint32{1} << (ADDRESS_BITS - 1);
    const uint32 x = static_cast<uint32>(address.X) ^ SIGN;
    const uint32 z = static_cast<uint32>(address.Z) ^ SIGN;
    uint64 key = 0;
    for (uint32 i = 0; i < ADDRESS_BITS; ++i)
    {
        key |= uint64{(x >> i) & 1U} << (2 * i);
        key |= uint64{(z >> i) & 1U} << (2 * i + 1);
    }
    return key;
}

void Extend(StaticCluster& inoutNode, math::Vector3d minimumWorld, math::Vector3d maximumWorld, float64 error) noexcept
{
    math::Vector3d& low = inoutNode.MinimumWorld;
    math::Vector3d& high = inoutNode.MaximumWorld;
    low = {math::Min(low.X, minimumWorld.X), math::Min(low.Y, minimumWorld.Y), math::Min(low.Z, minimumWorld.Z)};
    high = {math::Max(high.X, maximumWorld.X), math::Max(high.Y, maximumWorld.Y), math::Max(high.Z, maximumWorld.Z)};
    inoutNode.ErrorMetres = math::Max(inoutNode.ErrorMetres, error);
}

// Postorder sorts ranges by last key ascending, then first key descending. Merge with the
// previous cook in one pass. A removed cell cannot shift unrelated subtrees out of the cache.
struct ClusterCook final
{
    const StaticClusterTree& Previous;
    foundation::BorrowedView<const StaticClusterMember> Members;
    foundation::Array<StaticCluster>& Nodes;
    usize Cursor = 0;
    uint32 Rebuilt = 0;

    [[nodiscard]] bool TryReuse(StaticCluster& inoutNode) noexcept
    {
        const uint64 first = Members[inoutNode.First].CellKey;
        const uint64 last = Members[inoutNode.First + inoutNode.Count - 1].CellKey;
        const foundation::BorrowedView<const StaticClusterMember> old = Previous.GetMembers();
        while (Cursor < Previous.GetNodes().GetSize())
        {
            const StaticCluster& prior = Previous.GetNodes()[Cursor];
            const uint64 oldFirst = old[prior.First].CellKey;
            const uint64 oldLast = old[prior.First + prior.Count - 1].CellKey;
            if (oldLast > last || (oldLast == last && oldFirst < first))
            {
                break;
            }
            ++Cursor;
            if (oldFirst != first || oldLast != last || prior.Count != inoutNode.Count)
            {
                continue;
            }
            if (inoutNode.IsLeaf() == true)
            {
                for (uint32 i = 0; i < prior.Count; ++i)
                {
                    if (old[prior.First + i] != Members[inoutNode.First + i])
                    {
                        return false;
                    }
                }
            }
            inoutNode.MinimumWorld = prior.MinimumWorld;
            inoutNode.MaximumWorld = prior.MaximumWorld;
            inoutNode.ErrorMetres = prior.ErrorMetres;
            return true;
        }
        return false;
    }

    // Split at the highest differing address bit. Depth is bounded by twice ADDRESS_BITS.
    [[nodiscard]] uint32 Build(uint32 first, uint32 end) noexcept
    {
        StaticCluster node{ .First = first, .Count = end - first };
        const uint64 difference = Members[first].CellKey ^ Members[end - 1].CellKey;
        const uint32 before = Rebuilt;
        if (difference != 0)
        {
            uint64 mask = uint64{1} << (2 * ADDRESS_BITS - 1);
            while ((difference & mask) == 0)
            {
                mask >>= 1;
            }
            uint32 middle = first + 1;
            while ((Members[middle].CellKey & mask) == 0)
            {
                ++middle;
            }
            node.Left = Build(first, middle);
            node.Right = Build(middle, end);
        }
        if (Rebuilt != before || TryReuse(node) == false)
        {
            ++Rebuilt;
            if (node.IsLeaf() == true)
            {
                node.MinimumWorld = Members[first].MinimumWorld;
                node.MaximumWorld = Members[first].MaximumWorld;
                for (uint32 i = first; i < end; ++i)
                {
                    const StaticClusterMember& member = Members[i];
                    Extend(node, member.MinimumWorld, member.MaximumWorld, member.Source.ErrorMetres);
                }
            }
            else
            {
                const StaticCluster& left = Nodes[node.Left];
                const StaticCluster& right = Nodes[node.Right];
                node.MinimumWorld = left.MinimumWorld;
                node.MaximumWorld = left.MaximumWorld;
                node.ErrorMetres = left.ErrorMetres;
                Extend(node, right.MinimumWorld, right.MaximumWorld, right.ErrorMetres);
            }
        }
        Nodes.Add(node); // The caller reserves the complete binary tree.
        return static_cast<uint32>(Nodes.GetSize() - 1);
    }
};
} // namespace

WorldCellStatus StaticClusterTree::Cook(const WorldCellManifestView& manifest,
                                        foundation::BorrowedView<const StaticScenery> scenery,
                                        uint32& outRebuilt) noexcept
{
    if (manifest.IsValid() == false || scenery.IsValid() == false || scenery.GetSize() > manifest.GetObjectCount())
    {
        return WorldCellStatus::InvalidArgument;
    }
    StaticClusterTree next;
    if (next.mMembers.TryEnsureCapacity(scenery.GetSize()) == false)
    {
        return WorldCellStatus::OutOfMemory;
    }
    for (const StaticScenery& source : scenery)
    {
        WorldCellObject object;
        WorldCell cell;
        if (source.SourceId == 0 || math::IsFinite(source.ErrorMetres) == false || source.ErrorMetres < 0 ||
            manifest.TryGetObject(source.Object, object) != WorldCellStatus::Ok ||
            object.Residency != WorldCellResidency::Cell ||
            manifest.TryGetCell(object.OwnerCell, cell) != WorldCellStatus::Ok)
        {
            return WorldCellStatus::InvalidArgument;
        }
        next.mMembers.Add({source, MakeCellKey(cell.Address), object.Minimum, object.Maximum, object.SourceDigest});
    }
    foundation::Array<StaticClusterMember>& members = next.mMembers;
    foundation::Sort(members.GetData(),
                     members.GetSize(),
                     [](const StaticClusterMember& a, const StaticClusterMember& b) {
                         return a.Source.SourceId < b.Source.SourceId;
                     });
    for (usize i = 1; i < members.GetSize(); ++i)
    {
        if (members[i].Source.SourceId == members[i - 1].Source.SourceId)
        {
            return WorldCellStatus::InvalidArgument;
        }
    }
    foundation::Sort(members.GetData(),
                     members.GetSize(),
                     [](const StaticClusterMember& a, const StaticClusterMember& b) {
                         return a.CellKey == b.CellKey ? a.Source.Object < b.Source.Object : a.CellKey < b.CellKey;
                     });
    usize cells = 0;
    for (usize i = 0; i < members.GetSize(); ++i)
    {
        if (i == 0 || members[i].CellKey != members[i - 1].CellKey)
        {
            ++cells;
        }
        else if (members[i].Source.Object == members[i - 1].Source.Object)
        {
            return WorldCellStatus::InvalidArgument;
        }
    }
    ClusterCook cook{*this, members, next.mNodes};
    if (cells > 0)
    {
        if (next.mNodes.TryEnsureCapacity(2 * cells - 1) == false)
        {
            return WorldCellStatus::OutOfMemory;
        }
        static_cast<void>(cook.Build(0, static_cast<uint32>(members.GetSize())));
    }
    next.mManifestDigest = manifest.GetHeader().ContentDigest;
    *this = foundation::Move(next);
    outRebuilt = cook.Rebuilt;
    return WorldCellStatus::Ok;
}
} // namespace ludus::content::world_cells
