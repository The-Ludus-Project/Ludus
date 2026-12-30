#include "internal/element_cache.hpp"

#include <ludus/foundation/base/checked_integer.hpp>
#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/sort.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/transform.hpp>

#include "internal/element_placement.hpp"
#include "internal/extraction.hpp"

#include <string_view>

namespace ludus::runtime::world_data::internal
{
namespace
{
using foundation::math::Affine3;

/// Collects one source into scratch storage and keeps the first refusal.
class ElementCollector final : public WorldElementWriter
{
public:
    // Both references outlive the collector, which lives for one provider call.
    ElementCollector(const ElementDefinition& definition, usize maxElements) noexcept
        : mDefinition(definition), mMaxElements(maxElements)
    {
    }

    [[nodiscard]] bool TryAdd(const Digest& key, BorrowedView<const HostValue> lanes) noexcept override
    {
        if (Status != WorldDataStatus::Ready)
        {
            return false;
        }
        if (Keys.GetSize() == mMaxElements)
        {
            return refuse(WorldDataStatus::Limit);
        }
        if (isValid(lanes) == false)
        {
            FailedKey = key;
            return refuse(WorldDataStatus::InvalidValue);
        }
        return (Keys.TryAdd(key) == true && Lanes.TryAddRange(lanes) == true) || refuse(WorldDataStatus::OutOfMemory);
    }

    [[nodiscard]] bool TryAddDependency(std::string_view entity) noexcept override
    {
        return Status == WorldDataStatus::Ready &&
               (Dependencies.TryAdd(HashKey(entity)) == true || refuse(WorldDataStatus::OutOfMemory));
    }

    [[nodiscard]] bool TryAddMerged(const Digest& key) noexcept override
    {
        return Status == WorldDataStatus::Ready && (Merged.TryAdd(key) == true || refuse(WorldDataStatus::OutOfMemory));
    }

    void AddOmission() noexcept override
    {
        ++OmittedCount;
    }

    WorldDataStatus Status = WorldDataStatus::Ready;
    Digest FailedKey;
    Array<Digest> Keys;
    Array<HostValue> Lanes;
    Array<uint64> Dependencies;
    Array<Digest> Merged;
    usize OmittedCount = 0;

private:
    [[nodiscard]] bool refuse(WorldDataStatus status) noexcept
    {
        Status = status;
        return false;
    }

    [[nodiscard]] bool isValid(BorrowedView<const HostValue> lanes) const noexcept
    {
        if (lanes.IsValid() == false || lanes.GetSize() != mDefinition.LaneCount)
        {
            return false;
        }
        for (usize i = 0; i < mDefinition.FieldCount; ++i)
        {
            const ElementField& field = mDefinition.Fields[i];
            float64 lengthSquared = 0;
            for (usize lane = field.FirstLane; lane < field.FirstLane + field.Lanes; ++lane)
            {
                if (lanes[lane].Type != field.Type || foundation::math::IsFinite(lanes[lane].Number) == false)
                {
                    return false;
                }
                lengthSquared += lanes[lane].Number * lanes[lane].Number;
            }
            if (field.Kind == WorldElementFieldKind::Direction &&
                foundation::math::Abs(lengthSquared - 1) > UNIT_TOLERANCE)
            {
                return false;
            }
        }
        return true;
    }

    const ElementDefinition& mDefinition;
    usize mMaxElements = 0;
};

[[nodiscard]] WorldDataStatus
FailProvider(WorldDataError& outError, WorldDataStatus status, std::string_view entity) noexcept
{
    switch (status)
    {
        case WorldDataStatus::Unsupported:
            return Fail(outError,
                        status,
                        "Choose an element operation that supports this entity's geometry, or exclude the entity",
                        entity);
        case WorldDataStatus::Unresolved:
            return Fail(outError,
                        status,
                        "Restore the geometry that the elements are extracted from, or rebind it",
                        entity);
        case WorldDataStatus::InvalidValue:
            return Fail(outError, status, "Repair the geometry that the elements are extracted from", entity);
        case WorldDataStatus::OutOfMemory:
            return FailMemory(outError);
        default:
            return Fail(outError, status, "Simplify the geometry that the elements are extracted from", entity);
    }
}

[[nodiscard]] WorldDataStatus PlaceSource(WorldDataSource& inoutSource,
                                          const ElementDefinition& definition,
                                          SourceElements& inoutItem,
                                          WorldDataCounters& inoutCounters,
                                          WorldDataError& outError) noexcept
{
    Affine3 entityToWorld;
    const std::string_view entity = inoutItem.Entity.View();
    const WorldDataStatus status = inoutSource.ReadPose(entity, entityToWorld);
    if (status != WorldDataStatus::Ready)
    {
        return Fail(outError, status, "Restore the entity whose pose its extracted elements follow", entity);
    }
    if (inoutItem.HasPose == true && inoutItem.Pose == entityToWorld)
    {
        return WorldDataStatus::Ready;
    }
    inoutItem.HasPose = false;
    if (inoutItem.Keys.IsEmpty() == true)
    {
        // A full plane has no edges but still needs the presented pose for visibility.
        inoutItem.Pose = entityToWorld;
        inoutItem.HasPose = true;
        return WorldDataStatus::Ready;
    }
    if (definition.HasDirection == true && CanFollowDirections(entityToWorld) == false)
    {
        return Fail(outError,
                    WorldDataStatus::InvalidValue,
                    "Remove mirroring, shear and uneven scale from the entity and its parents, because the unit "
                    "directions of its elements cannot follow them",
                    entity);
    }
    inoutItem.World.Clear();
    if (inoutItem.World.TryAddRange(inoutItem.Local) == false)
    {
        return FailMemory(outError);
    }
    usize failed = 0;
    if (PlaceElements(definition, entityToWorld, inoutItem.World, failed) == false)
    {
        (void)Fail(outError, WorldDataStatus::InvalidValue, "Move the entity closer to the World origin", entity);
        outError.Element = inoutItem.Keys[failed];
        outError.HasElement = true;
        return WorldDataStatus::InvalidValue;
    }
    inoutCounters.PlacedElements += inoutItem.Keys.GetSize();
    inoutItem.Pose = entityToWorld;
    inoutItem.HasPose = true;
    return WorldDataStatus::Ready;
}

[[nodiscard]] bool
FilterSource(const ElementDefinition& definition, SourceElements& inoutItem, WorldDataCounters& inoutCounters) noexcept
{
    const usize count = inoutItem.Keys.GetSize();
    if (inoutItem.IsKept.TryResize(count) == false)
    {
        return false;
    }
    const Array<HostValue>& values = definition.HasPose == true ? inoutItem.World : inoutItem.Local;
    for (usize element = 0; element < count; ++element)
    {
        const HostValue* lanes = values.GetData() + element * definition.LaneCount;
        const bool isKept = definition.Keeps(inoutItem.Entity.View(), inoutItem.Keys[element], lanes);
        inoutItem.IsKept[element] = isKept == true ? 1 : 0;
    }
    inoutCounters.FilteredElements += definition.HasSubset == true || definition.PredicateCount != 0 ? count : 0;
    return true;
}

/// Order the keys and report whether they are unique.
[[nodiscard]] bool SortKeys(const Array<Digest>& keys, Array<uint32>& inoutOrder, usize& outDuplicate) noexcept
{
    for (usize i = 0; i < keys.GetSize(); ++i)
    {
        inoutOrder[i] = static_cast<uint32>(i);
    }
    foundation::Sort(inoutOrder.GetData(), inoutOrder.GetSize(), [&keys](uint32 left, uint32 right) noexcept {
        return CompareDigests(keys[left], keys[right]) < 0;
    });
    for (usize i = 1; i < inoutOrder.GetSize(); ++i)
    {
        if (keys[inoutOrder[i - 1]] == keys[inoutOrder[i]])
        {
            outDuplicate = inoutOrder[i];
            return false;
        }
    }
    return true;
}
} // namespace

usize SourceElements::Find(const Digest& key) const noexcept
{
    usize first = 0;
    usize last = Order.GetSize();
    while (first < last)
    {
        const usize middle = first + (last - first) / 2;
        const int32 order = CompareDigests(Keys[Order[middle]], key);
        if (order == 0)
        {
            return Order[middle];
        }
        if (order < 0)
        {
            first = middle + 1;
        }
        else
        {
            last = middle;
        }
    }
    return Keys.GetSize();
}

bool SourceElements::IsMerged(const Digest& key) const noexcept
{
    for (const Digest& merged : Merged)
    {
        if (merged == key)
        {
            return true;
        }
    }
    return false;
}

void ElementCache::Reset() noexcept
{
    mSources.Clear();
    mLinks.Clear();
    mShouldInspectAll = false;
    mAreLinksStale = false;
    mHasFailed = false;
}

bool ElementCache::markSource(std::string_view entity) noexcept
{
    usize first = 0;
    usize last = mSources.GetSize();
    while (first < last)
    {
        const usize middle = first + (last - first) / 2;
        if (mSources[middle].Entity.View() < entity)
        {
            first = middle + 1;
        }
        else
        {
            last = middle;
        }
    }
    if (first == mSources.GetSize() || mSources[first].Entity.View() != entity)
    {
        return false;
    }
    mSources[first].ShouldInspect = true;
    return true;
}

bool ElementCache::Mark(const ElementDefinition& definition, const WorldChange& change) noexcept
{
    const bool isPlacement = change.Kind == WorldChangeKind::Placement;
    if (isPlacement == false && change.Component.empty() == false &&
        definition.UsesComponent(change.Component) == false)
    {
        return false;
    }
    // A new or removed entity can join or leave a source that does not name it yet.
    if (change.Kind == WorldChangeKind::Structure || mHasFailed == true)
    {
        mShouldInspectAll = true;
        return true;
    }
    // A source's own placement cannot change its local elements.
    bool isMarked = isPlacement == false && markSource(change.Entity) == true;
    const uint64 entity = HashKey(change.Entity);
    usize first = 0;
    usize last = mLinks.GetSize();
    while (first < last)
    {
        const usize middle = first + (last - first) / 2;
        if (mLinks[middle].Entity < entity)
        {
            first = middle + 1;
        }
        else
        {
            last = middle;
        }
    }
    for (; first < mLinks.GetSize() && mLinks[first].Entity == entity; ++first)
    {
        mSources[mLinks[first].Source].ShouldInspect = true;
        isMarked = true;
    }
    return isMarked;
}

WorldDataStatus ElementCache::Align(BorrowedView<const WorldQueryMember> members, WorldDataError& outError) noexcept
{
    bool isAligned = members.GetSize() == mSources.GetSize();
    for (usize i = 0; isAligned == true && i < members.GetSize(); ++i)
    {
        isAligned = mSources[i].Entity.View() == members[i].Key.View();
    }
    if (isAligned == true)
    {
        return WorldDataStatus::Ready;
    }
    Array<SourceElements> next;
    if (next.TryResize(members.GetSize()) == false)
    {
        return FailMemory(outError);
    }
    usize old = 0;
    for (usize i = 0; i < members.GetSize(); ++i)
    {
        while (old < mSources.GetSize() && mSources[old].Entity.View() < members[i].Key.View())
        {
            ++old;
        }
        if (old < mSources.GetSize() && mSources[old].Entity.View() == members[i].Key.View())
        {
            next[i] = foundation::Move(mSources[old++]);
        }
        else
        {
            next[i].Entity = members[i].Key;
        }
    }
    mSources.Swap(next);
    mLinks.Clear();
    mAreLinksStale = true;
    return WorldDataStatus::Ready;
}

bool ElementCache::linkDependencies() noexcept
{
    if (mAreLinksStale == false)
    {
        return true;
    }
    mLinks.Clear();
    for (usize i = 0; i < mSources.GetSize(); ++i)
    {
        for (const uint64 entity : mSources[i].Dependencies)
        {
            if (mLinks.TryAdd({ .Entity = entity, .Source = static_cast<uint32>(i) }) == false)
            {
                mLinks.Clear();
                return false;
            }
        }
    }
    foundation::Sort(mLinks.GetData(), mLinks.GetSize(), [](const Link& left, const Link& right) noexcept {
        return left.Entity != right.Entity ? left.Entity < right.Entity : left.Source < right.Source;
    });
    mAreLinksStale = false;
    return true;
}

WorldDataStatus ElementCache::inspect(const ElementDefinition& definition,
                                      WorldDataCounters& inoutCounters,
                                      WorldDataError& outError) noexcept
{
    usize total = 0;
    for (SourceElements& item : mSources)
    {
        if (item.ShouldInspect == true)
        {
            WorldElementInspection inspection;
            ++inoutCounters.Inspections;
            const WorldDataStatus status =
                definition.ProviderOrNull->Inspect(definition.Operation, item.Entity.View(), inspection);
            if (status != WorldDataStatus::Ready)
            {
                return FailProvider(outError, status, item.Entity.View());
            }
            if (inspection.MaxElements > definition.MaxPerSource)
            {
                return FailBound(outError,
                                 WorldDataStatus::Limit,
                                 {
                                     .Required = inspection.MaxElements,
                                     .What = "elements of this entity",
                                     .Allowed = definition.MaxPerSource,
                                     .Repair = "Simplify its geometry or split it into several entities",
                                 },
                                 item.Entity.View());
            }
            item.Inspection = inspection;
        }
        if (foundation::TryAdd(total, item.Inspection.MaxElements, total) == false)
        {
            total = ~usize{0};
        }
    }
    return total <= definition.MaxElements
               ? WorldDataStatus::Ready
               : FailBound(outError,
                           WorldDataStatus::Limit,
                           {
                               .Required = total,
                               .What = "possible elements before filtering",
                               .Allowed = definition.MaxElements,
                               .Repair = "Narrow the entity selection or raise the element bound",
                           });
}

WorldDataStatus ElementCache::extract(const ElementDefinition& definition,
                                      SourceElements& inoutItem,
                                      WorldDataCounters& inoutCounters,
                                      WorldDataError& outError) noexcept
{
    const std::string_view entity = inoutItem.Entity.View();
    ElementCollector collector(definition, inoutItem.Inspection.MaxElements);
    ++inoutCounters.Expansions;
    const WorldDataStatus status = definition.ProviderOrNull->Extract(definition.Operation, entity, collector);
    if (collector.Status == WorldDataStatus::InvalidValue)
    {
        (void)Fail(outError,
                   WorldDataStatus::InvalidValue,
                   "Let the provider write finite lanes of the declared types and unit-length directions",
                   entity);
        outError.Element = collector.FailedKey;
        outError.HasElement = true;
        return WorldDataStatus::InvalidValue;
    }
    if (collector.Status == WorldDataStatus::Limit)
    {
        return Fail(outError,
                    WorldDataStatus::Limit,
                    "Let the provider report a bound that covers every element of this entity",
                    entity);
    }
    if (collector.Status != WorldDataStatus::Ready || status != WorldDataStatus::Ready)
    {
        return FailProvider(outError, collector.Status != WorldDataStatus::Ready ? collector.Status : status, entity);
    }
    Array<uint32> order;
    if (order.TryResize(collector.Keys.GetSize()) == false)
    {
        return FailMemory(outError);
    }
    usize duplicate = 0;
    if (SortKeys(collector.Keys, order, duplicate) == false)
    {
        (void)Fail(outError,
                   WorldDataStatus::InvalidValue,
                   "Let the provider give each element of this entity its own key",
                   entity);
        outError.Element = collector.Keys[duplicate];
        outError.HasElement = true;
        return WorldDataStatus::InvalidValue;
    }
    inoutCounters.ExtractedElements += collector.Keys.GetSize();
    inoutItem.Keys.Swap(collector.Keys);
    inoutItem.Order.Swap(order);
    inoutItem.Local.Swap(collector.Lanes);
    inoutItem.Dependencies.Swap(collector.Dependencies);
    inoutItem.Merged.Swap(collector.Merged);
    inoutItem.OmittedCount = collector.OmittedCount;
    inoutItem.Revision = inoutItem.Inspection.Revision;
    inoutItem.HasElements = true;
    inoutItem.HasPose = false;
    inoutItem.IsReplaced = true;
    mAreLinksStale = true;
    return WorldDataStatus::Ready;
}

WorldDataStatus ElementCache::checkSubset(const ElementDefinition& definition, WorldDataError& outError) const noexcept
{
    usize source = 0;
    for (const SavedElement& saved : definition.Subset)
    {
        while (source < mSources.GetSize() && mSources[source].Entity.View() < saved.Entity.View())
        {
            ++source;
        }
        const bool hasSource = source < mSources.GetSize() && mSources[source].Entity.View() == saved.Entity.View();
        if (hasSource == true && mSources[source].Find(saved.Key) != mSources[source].Keys.GetSize())
        {
            continue;
        }
        const char* repair = "Rebind the saved element, whose entity is no longer selected";
        if (hasSource == true)
        {
            repair = mSources[source].IsMerged(saved.Key) == true
                         ? "Rebind the saved element, which is ambiguous because it now coincides with another one"
                         : "Rebind the saved element, which this entity no longer has";
        }
        (void)Fail(outError, WorldDataStatus::Unresolved, repair, saved.Entity.View());
        outError.Element = saved.Key;
        outError.HasElement = true;
        return WorldDataStatus::Unresolved;
    }
    return WorldDataStatus::Ready;
}

WorldDataStatus ElementCache::expand(WorldDataSource& inoutSource,
                                     const ElementDefinition& definition,
                                     BorrowedView<uint8> inoutIsDirty,
                                     WorldDataCounters& inoutCounters,
                                     WorldDataError& outError) noexcept
{
    for (usize i = 0; mShouldInspectAll == true && i < mSources.GetSize(); ++i)
    {
        mSources[i].ShouldInspect = true;
    }
    mShouldInspectAll = false;
    // Bound the whole expansion before starting any of it.
    WorldDataStatus status = inspect(definition, inoutCounters, outError);
    for (usize i = 0; status == WorldDataStatus::Ready && i < mSources.GetSize(); ++i)
    {
        SourceElements& item = mSources[i];
        if (item.ShouldInspect == true &&
            (item.HasElements == false || (item.Revision == item.Inspection.Revision) == false))
        {
            status = extract(definition, item, inoutCounters, outError);
        }
        item.ShouldInspect = item.ShouldInspect == true && status != WorldDataStatus::Ready;
    }
    if (status != WorldDataStatus::Ready)
    {
        return status;
    }
    for (usize i = 0; i < mSources.GetSize(); ++i)
    {
        SourceElements& item = mSources[i];
        if (definition.ShouldRejectOmissions == true && item.OmittedCount != 0)
        {
            return Fail(outError,
                        WorldDataStatus::Incomplete,
                        "Repair the parts of this entity that the element operation cannot represent, or accept "
                        "partial coverage",
                        item.Entity.View());
        }
        inoutIsDirty[i] = inoutIsDirty[i] != 0 || item.IsReplaced == true ? 1 : 0;
        if (inoutIsDirty[i] == 0)
        {
            continue;
        }
        if (definition.HasPose == true)
        {
            status = PlaceSource(inoutSource, definition, item, inoutCounters, outError);
            if (status != WorldDataStatus::Ready)
            {
                return status;
            }
        }
        if (FilterSource(definition, item, inoutCounters) == false)
        {
            return FailMemory(outError);
        }
    }
    return checkSubset(definition, outError);
}

WorldDataStatus ElementCache::Expand(WorldDataSource& inoutSource,
                                     const ElementDefinition& definition,
                                     BorrowedView<uint8> inoutIsDirty,
                                     WorldDataCounters& inoutCounters,
                                     WorldDataError& outError) noexcept
{
    WorldDataStatus status = expand(inoutSource, definition, inoutIsDirty, inoutCounters, outError);
    if (linkDependencies() == false && status == WorldDataStatus::Ready)
    {
        status = FailMemory(outError);
    }
    mHasFailed = status != WorldDataStatus::Ready;
    return status;
}

void ElementCache::Publish() noexcept
{
    for (SourceElements& item : mSources)
    {
        item.IsReplaced = false;
    }
}

const HostValue* ElementCache::GetLanes(const ElementDefinition& definition, usize member) const noexcept
{
    const SourceElements& item = mSources[member];
    const Array<HostValue>& values = definition.HasPose == true ? item.World : item.Local;
    return values.GetData();
}
} // namespace ludus::runtime::world_data::internal
