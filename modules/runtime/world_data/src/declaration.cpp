#include "internal/declaration.hpp"

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/sort.hpp>

namespace ludus::runtime::world_data::internal
{
namespace
{
using content::identity_records::WorldQueryMember;

[[nodiscard]] bool AreBytesEqual(const uint8* left, const uint8* right, usize count) noexcept
{
    for (usize i = 0; i < count; ++i)
    {
        if (left[i] != right[i])
        {
            return false;
        }
    }
    return true;
}

void CopyBytes(uint8* outDestination, const uint8* source, usize count) noexcept
{
    for (usize i = 0; i < count; ++i)
    {
        outDestination[i] = source[i];
    }
}

/// Append an ascending row to storage that Gather reserved.
void AppendRow(Array<WorldDataRange>& inoutRanges, usize row) noexcept
{
    const usize count = inoutRanges.GetSize();
    if (count != 0 && inoutRanges[count - 1].First + inoutRanges[count - 1].Count == row)
    {
        ++inoutRanges[count - 1].Count;
        return;
    }
    LUDUS_REQUIRE(inoutRanges.TryAdd({ .First = row, .Count = 1 }) == true);
}
} // namespace

void PendingWork::MarkRow(usize row) noexcept
{
    if (row >= IsMarked.GetSize())
    {
        IsFull = true;
        return;
    }
    if (IsMarked[row] != 0)
    {
        return;
    }
    if (Rows.TryAdd(static_cast<uint32>(row)) == false)
    {
        IsFull = true;
        return;
    }
    IsMarked[row] = 1;
}

bool PendingWork::ResetRows(usize rowCount) noexcept
{
    Rows.Clear();
    IsMarked.Clear();
    return IsMarked.TryResize(rowCount);
}

WorldDataStatus
Declaration::Compile(const WorldDataDeclaration& declaration, uint64 revision, WorldDataError& outError) noexcept
{
    const WorldDataStatus status = CompileDefinition(declaration, mDefinition, outError);
    ExecutorOrNull = declaration.ExecutorOrNull;
    MarkFull(revision);
    return status;
}

void Declaration::SetDefinition(Definition&& definition, uint64 revision) noexcept
{
    if (mDefinition.Elements.HasSameExtraction(definition.Elements) == false)
    {
        mElements.Reset();
    }
    mDefinition = foundation::Move(definition);
    MarkFull(revision);
}

const Index& Declaration::getNewestIndex() const noexcept
{
    return IsRunning == true && Work.IsSelecting == true ? Work.Next : mIndex;
}

bool Declaration::Mark(const WorldChange& change, uint64 revision) noexcept
{
    const Index& index = getNewestIndex();
    const Impact impact = ClassifyChange(mDefinition, index, change);
    bool isAffected = Pending.IsFull == true || impact.ShouldSelect == true || impact.IsSharedAffected == true;
    if (impact.IsRowAffected == true)
    {
        const usize row = FindMember(index.Selection.Members, change.Entity);
        if (row != index.Selection.Members.GetSize())
        {
            Pending.MarkRow(row);
            isAffected = true;
        }
    }
    if (impact.AreDescendantsAffected == true)
    {
        usize count = 0;
        const usize first = FindDescendantRows(index, change.Entity, count);
        for (usize i = first; i < first + count; ++i)
        {
            Pending.MarkRow(index.Ancestors[i].Row);
        }
        isAffected = isAffected == true || count != 0;
    }
    if (mDefinition.Elements.IsActive() == true)
    {
        isAffected = mElements.Mark(mDefinition.Elements, change) == true || isAffected == true;
    }
    if (isAffected == false)
    {
        return false;
    }
    Pending.ShouldSelect = Pending.ShouldSelect == true || impact.ShouldSelect == true;
    Pending.ShouldReadShared = Pending.ShouldReadShared == true || impact.IsSharedAffected == true;
    Pending.IsAnnounced = false;
    Pending.Since = Pending.Since == 0 ? revision : Pending.Since;
    return true;
}

void Declaration::MarkFull(uint64 revision) noexcept
{
    Pending.IsFull = true;
    Pending.IsAnnounced = false;
    Pending.Since = Pending.Since == 0 ? revision : Pending.Since;
}

WorldDataStatus Declaration::failMemory() noexcept
{
    return FailMemory(Error);
}

bool Declaration::isSharedChanged() const noexcept
{
    if (mShared.GetSize() != Work.Shared.GetSize())
    {
        return true;
    }
    for (usize lane = 0; lane < mShared.GetSize(); ++lane)
    {
        if (mShared[lane].Number != Work.Shared[lane].Number)
        {
            return true;
        }
    }
    return false;
}

const Index& Declaration::getCandidateIndex() const noexcept
{
    return Work.IsSelecting == true ? Work.Next : mIndex;
}

BorrowedView<const uint32> Declaration::getRowMembers() const noexcept
{
    return mDefinition.Elements.IsActive() == true ? Work.Elements.Members : Work.Rows;
}

// Flag the sources whose rows may differ: a committed change marked them, or their authored fields changed.
bool Declaration::markDirtyMembers(bool isEveryRowDirty) noexcept
{
    const Array<WorldQueryMember>& previous = mIndex.Selection.Members;
    const Array<WorldQueryMember>& next = getCandidateIndex().Selection.Members;
    ElementCandidate& candidate = Work.Elements;
    candidate.IsDirty.Clear();
    if (MatchMembers(previous, next, Work.IsSelecting == false, candidate.Previous) == false ||
        candidate.IsDirty.TryResize(next.GetSize()) == false)
    {
        return false;
    }
    for (usize member = 0; member < next.GetSize(); ++member)
    {
        const uint32 old = candidate.Previous[member];
        const bool isDirty =
            isEveryRowDirty == true || old == NO_ROW ||
            (Work.IsSelecting == true &&
             (Pending.IsMarked[old] != 0 || (previous[old].FieldRevision == next[member].FieldRevision) == false));
        candidate.IsDirty[member] = isDirty == true ? 1 : 0;
    }
    for (usize i = 0; Work.IsSelecting == false && i < Work.Taken.GetSize(); ++i)
    {
        candidate.IsDirty[Work.Taken[i]] = 1;
    }
    return true;
}

// The previous version may hold the rows of a producer collection, whose keys are not entity keys.
bool Declaration::findRemovedMembers() noexcept
{
    const Array<WorldQueryMember>& next = getCandidateIndex().Selection.Members;
    for (const WorldQueryMember& member : getPublishedMembers())
    {
        if (FindMember(next, member.Key.View()) == next.GetSize() && Work.Removed.TryAdd(member.Key) == false)
        {
            return false;
        }
    }
    return true;
}

// Extract, place and filter the elements, then compact them into rows. The cache belongs to the newest
// gathered members and survives a failure, because its contents are checked against their own inputs.
WorldDataStatus
Declaration::expand(WorldDataSource& inoutSource, bool isEveryRowDirty, WorldDataCounters& inoutCounters) noexcept
{
    const Array<WorldQueryMember>& members = getCandidateIndex().Selection.Members;
    if (Work.IsFull == true)
    {
        mElements.InspectAll();
    }
    if (markDirtyMembers(isEveryRowDirty) == false)
    {
        return failMemory();
    }
    WorldDataStatus status = mElements.Align(members, Error);
    if (status == WorldDataStatus::Ready)
    {
        status = mElements.Expand(inoutSource, mDefinition.Elements, Work.Elements.IsDirty, inoutCounters, Error);
    }
    if (status == WorldDataStatus::Ready)
    {
        status = PlanElementRows(
            {
                .Definition = mDefinition.Elements,
                .Cache = mElements,
                .Capacity = mDefinition.Capacity,
                .PreviousMembers = mIndex.Selection.Members,
                .Members = members,
                .Published = mPublished.Elements,
            },
            Work.Elements,
            { .Rows = Work.Rows, .Origins = Work.Origins, .IsRemapped = Work.IsRemapped },
            Error);
    }
    if (status != WorldDataStatus::Ready)
    {
        return status;
    }
    Work.IsReplacing = Work.IsSelecting == true || Work.IsRemapped == true;
    const usize rowCount = Work.Elements.Next.Rows.GetSize();
    if ((Work.IsSelecting == true && findRemovedMembers() == false) ||
        Work.ChangedRows.TryEnsureCapacity(rowCount) == false ||
        (Work.IsReplacing == true && Work.Bytes.TryResize(rowCount * mDefinition.Stride) == false))
    {
        return failMemory();
    }
    return WorldDataStatus::Ready;
}

const Array<WorldQueryMember>& Declaration::getPublishedMembers() const noexcept
{
    return mPublished.IsCollection == true ? mPublished.Collected : mIndex.Selection.Members;
}

// Merge the published and selected members, both in ascending key order. A row is copied when its entity
// kept its row data: no committed change marked it and its authored fields have the same revision.
bool Declaration::planSelectedRows(bool isEveryRowDirty) noexcept
{
    const Array<WorldQueryMember>& previous = getPublishedMembers();
    const Array<WorldQueryMember>& next =
        mDefinition.Producer.IsCollection == true ? Work.Collected : Work.Next.Selection.Members;
    if (Work.Origins.TryResize(next.GetSize()) == false ||
        Work.Bytes.TryResize(next.GetSize() * mDefinition.Stride) == false)
    {
        return false;
    }
    usize old = 0;
    for (usize row = 0; row < next.GetSize(); ++row)
    {
        const WorldQueryMember& member = next[row];
        while (old < previous.GetSize() && previous[old].Key.View() < member.Key.View())
        {
            if (Work.Removed.TryAdd(previous[old].Key) == false)
            {
                return false;
            }
            ++old;
        }
        const bool isKept = old < previous.GetSize() && previous[old].Key.View() == member.Key.View();
        const bool canCopy = isKept == true && isEveryRowDirty == false && Pending.IsMarked[old] == 0 &&
                             previous[old].FieldRevision == member.FieldRevision;
        Work.Origins[row] = canCopy == true ? static_cast<uint32>(old) : NO_ROW;
        if (canCopy == false && Work.Rows.TryAdd(static_cast<uint32>(row)) == false)
        {
            return false;
        }
        Work.IsRemapped = Work.IsRemapped == true || isKept == false;
        old += isKept == true ? 1 : 0;
    }
    for (; old < previous.GetSize(); ++old)
    {
        if (Work.Removed.TryAdd(previous[old].Key) == false)
        {
            return false;
        }
    }
    Work.IsRemapped = Work.IsRemapped == true || Work.Removed.GetSize() != 0;
    return Work.ChangedRows.TryEnsureCapacity(next.GetSize());
}

bool Declaration::planMarkedRows(bool isEveryRowDirty) noexcept
{
    const usize count = mIndex.Selection.Members.GetSize();
    if (isEveryRowDirty == true)
    {
        if (Work.Rows.TryResize(count) == false)
        {
            return false;
        }
        for (usize row = 0; row < count; ++row)
        {
            Work.Rows[row] = static_cast<uint32>(row);
        }
    }
    else
    {
        if (Work.Rows.TryAddRange(Work.Taken) == false)
        {
            return false;
        }
        foundation::Sort(Work.Rows.GetData(), Work.Rows.GetSize(), [](uint32 left, uint32 right) noexcept {
            return left < right;
        });
    }
    return Work.ChangedRows.TryEnsureCapacity(Work.Rows.GetSize());
}

WorldDataStatus
Declaration::Gather(WorldDataSource& inoutSource, uint64 revision, WorldDataCounters& inoutCounters) noexcept
{
    Work.IsFull = Pending.IsFull;
    Work.IsSelecting = Pending.IsFull == true || Pending.ShouldSelect == true;
    Work.IsReadingShared = Work.IsSelecting == true || Pending.ShouldReadShared == true;
    Work.Since = Pending.Since;
    Work.Revision = revision;
    Work.Taken.Clear();
    Work.Taken.Swap(Pending.Rows);
    Pending.IsFull = false;
    Pending.ShouldSelect = false;
    Pending.ShouldReadShared = false;
    Pending.Since = 0;
    Work.Rows.Clear();
    Work.Removed.Clear();
    Work.ChangedRows.Clear();
    Work.IsRemapped = false;
    Work.IsReplacing = Work.IsSelecting;
    Error = {};

    if (Work.IsSelecting == false)
    {
        // Selection still needs the flags to tell which kept rows changed.
        for (const uint32 row : Work.Taken)
        {
            Pending.IsMarked[row] = 0;
        }
    }
    else
    {
        ++inoutCounters.Selections;
        const WorldDataStatus status = BuildIndex(inoutSource, mDefinition, Work.Next, Error);
        if (status != WorldDataStatus::Ready)
        {
            return status;
        }
    }
    if (Work.IsReadingShared == true)
    {
        const WorldDataStatus status = ReadShared(inoutSource, mDefinition, Work.Shared, Error);
        if (status != WorldDataStatus::Ready)
        {
            return status;
        }
    }
    const bool isEveryRowDirty = Work.IsFull == true || (Work.IsReadingShared == true && isSharedChanged() == true);
    const Index& index = getCandidateIndex();
    const bool isExpanded = mDefinition.Elements.IsActive();
    if (isExpanded == true)
    {
        const WorldDataStatus status = expand(inoutSource, isEveryRowDirty, inoutCounters);
        if (status != WorldDataStatus::Ready)
        {
            return status;
        }
    }
    else
    {
        Work.Elements.Clear();
        if (mDefinition.Producer.IsCollection == true)
        {
            // A collection may reduce or expand the selection. Plan output rows only after evaluation.
            Work.IsReplacing = true;
            if (Work.Rows.TryResize(index.Selection.Members.GetSize()) == false)
            {
                return failMemory();
            }
            for (usize row = 0; row < Work.Rows.GetSize(); ++row)
            {
                Work.Rows[row] = static_cast<uint32>(row);
            }
        }
        else if ((Work.IsSelecting == true ? planSelectedRows(isEveryRowDirty) : planMarkedRows(isEveryRowDirty)) ==
                 false)
        {
            return failMemory();
        }
    }
    const WorldDataStatus status = ReadRows(inoutSource,
                                            mDefinition,
                                            index.Selection.Members,
                                            getRowMembers(),
                                            Work.IsReadingShared == true ? Work.Shared : mShared,
                                            Work.Values,
                                            Error);
    if (status != WorldDataStatus::Ready)
    {
        return status;
    }
    if (isExpanded == true)
    {
        WriteElementLanes(mDefinition, mElements, Work.Elements, Work.Values);
    }
    inoutCounters.RowVisits += Work.Rows.GetSize();
    if (mDefinition.Producer.IsCollection == false &&
        Work.Staged.TryResize(Work.Rows.GetSize() * mDefinition.Stride) == false)
    {
        return failMemory();
    }
    // From here later commits mark members of the candidate's index.
    if (Work.IsSelecting == true && Pending.ResetRows(index.Selection.Members.GetSize()) == false)
    {
        return failMemory();
    }
    return WorldDataStatus::Ready;
}

WorldDataStatus Declaration::Pack() noexcept
{
    const render_script_staging::WorldRecordResult result =
        mDefinition.Plan.Pack(mDefinition.LayoutKey, Work.Rows.GetSize(), Work.Values, Work.Staged);
    return result.Code == render_script_staging::Status::Ready ? WorldDataStatus::Ready : FailPack(result);
}

WorldDataStatus Declaration::FailPack(const render_script_staging::WorldRecordResult& result) noexcept
{
    const BorrowedView<const uint32> members = getRowMembers();
    const bool hasEntity = mDefinition.Producer.IsCollection == false && result.Row < members.GetSize();
    (void)Fail(Error,
               WorldDataStatus::InvalidValue,
               result.Repair,
               hasEntity == true ? getCandidateIndex().Selection.Members[members[result.Row]].Key.View()
                                 : std::string_view{});
    if (hasEntity == true && mDefinition.Elements.IsActive() == true)
    {
        Error.Element = Work.Elements.Next.Rows[Work.Rows[result.Row]].Key;
        Error.HasElement = true;
    }
    return WorldDataStatus::InvalidValue;
}

// Build the replacement beside the published bytes, then compare by row position, because a consumer
// patches positions rather than identities.
void Declaration::assembleSelected() noexcept
{
    const usize stride = mDefinition.Stride;
    const usize count = Work.Origins.GetSize();
    const bool isSameLayout =
        mPublished.Version != 0 && mPublished.LayoutKey == mDefinition.LayoutKey && mPublished.Stride == stride;
    const usize comparable = isSameLayout == true ? mPublished.Bytes.GetSize() / stride : 0;
    usize staged = 0;
    for (usize row = 0; row < count; ++row)
    {
        const uint32 origin = Work.Origins[row];
        const uint8* source =
            origin == NO_ROW ? Work.Staged.GetData() + stride * staged++ : mPublished.Bytes.GetData() + stride * origin;
        uint8* destination = Work.Bytes.GetData() + stride * row;
        CopyBytes(destination, source, stride);
        if (row >= comparable || AreBytesEqual(destination, mPublished.Bytes.GetData() + stride * row, stride) == false)
        {
            AppendRow(Work.ChangedRows, row);
        }
    }
    mPublished.Bytes.Swap(Work.Bytes);
}

void Declaration::patchMarked() noexcept
{
    const usize stride = mDefinition.Stride;
    for (usize i = 0; i < Work.Rows.GetSize(); ++i)
    {
        const uint8* source = Work.Staged.GetData() + stride * i;
        uint8* destination = mPublished.Bytes.GetData() + stride * Work.Rows[i];
        if (AreBytesEqual(destination, source, stride) == false)
        {
            CopyBytes(destination, source, stride);
            AppendRow(Work.ChangedRows, Work.Rows[i]);
        }
    }
}

bool Declaration::Publish(WorldDataCounters& inoutCounters) noexcept
{
    const bool isFirst = mPublished.Version == 0;
    const bool isExpanded = mDefinition.Elements.IsActive();
    const bool isSameLayout = mPublished.LayoutKey == mDefinition.LayoutKey &&
                              mPublished.Capacity == mDefinition.Capacity && mPublished.IsExpanded == isExpanded;
    if (Work.IsReplacing == true)
    {
        assembleSelected();
    }
    else
    {
        patchMarked();
    }
    if (Work.IsSelecting == true)
    {
        mIndex.Swap(Work.Next);
    }
    if (isExpanded == true)
    {
        mElements.Publish();
    }
    mPublished.Elements.Swap(Work.Elements.Next);
    mPublished.IsCollection = mDefinition.Producer.IsCollection;
    if (mPublished.IsCollection == true)
    {
        mPublished.Collected.Swap(Work.Collected);
    }
    if (Work.IsReadingShared == true)
    {
        mShared.Swap(Work.Shared);
    }
    mPublished.FirstRevision = Work.Revision;
    if (isFirst == false && isSameLayout == true && Work.IsRemapped == false && Work.ChangedRows.GetSize() == 0 &&
        Work.Elements.IsSummaryChanged == false)
    {
        ++inoutCounters.Unchanged;
        return false;
    }
    ++mPublished.Version;
    mPublished.LayoutKey = mDefinition.LayoutKey;
    mPublished.Stride = mDefinition.Stride;
    mPublished.Capacity = mDefinition.Capacity;
    // Rows of entities and rows of elements never have the same owner.
    mPublished.IsRemapped = isFirst == true || Work.IsRemapped == true || mPublished.IsExpanded != isExpanded;
    mPublished.ChangedRows.Swap(Work.ChangedRows);
    mPublished.Removed.Swap(Work.Removed);
    mPublished.RemovedElements.Swap(Work.Elements.Removed);
    mPublished.IsExpanded = isExpanded;
    for (const WorldDataRange& range : mPublished.ChangedRows)
    {
        inoutCounters.ChangedBytes += uint64{range.Count} * mPublished.Stride;
    }
    ++inoutCounters.Publications;
    return true;
}

void Declaration::Restore() noexcept
{
    Pending.Since = Work.Since == 0 ? Pending.Since : Work.Since;
    Pending.ShouldSelect = Pending.ShouldSelect == true || Work.IsSelecting == true;
    Pending.ShouldReadShared = Pending.ShouldReadShared == true || Work.IsReadingShared == true;
    Pending.IsFull = Pending.IsFull == true || Work.IsFull == true;
    if (Work.IsSelecting == true)
    {
        // Rows marked meanwhile belong to the dropped index. Only a running job can have any.
        Pending.IsFull = Pending.IsFull == true || Pending.Rows.GetSize() != 0;
        Pending.IsFull = Pending.ResetRows(mIndex.Selection.Members.GetSize()) == false || Pending.IsFull == true;
    }
    for (const uint32 row : Work.Taken)
    {
        Pending.MarkRow(row);
    }
}

uint64 Declaration::getLastRevision(uint64 newestRevision) const noexcept
{
    const uint64 since = IsRunning == true && Work.Since != 0 ? Work.Since : Pending.Since;
    return since == 0 ? newestRevision : since - 1;
}

bool Declaration::Represents(uint64 revision, uint64 newestRevision) const noexcept
{
    return mPublished.Version != 0 && revision >= mPublished.FirstRevision &&
           revision <= getLastRevision(newestRevision);
}

bool Declaration::TryGetElementPose(const WorldElementSourceVersion& source,
                                    foundation::math::Affine3& outEntityToWorld) const noexcept
{
    const ElementDefinition& definition = mDefinition.Elements;
    if (definition.ProviderOrNull != &source.Provider || definition.Operation != source.Operation ||
        definition.HasPose == false || source.Member >= getPublishedMembers().GetSize() ||
        Error.Status != WorldDataStatus::Ready || IsRunning == true)
    {
        return false;
    }
    const SourceElements& item = mElements.GetSource(source.Member);
    if (item.HasPose == false || (item.Revision == source.Revision) == false)
    {
        return false;
    }
    outEntityToWorld = item.Pose;
    return true;
}

WorldDataRecords Declaration::GetRecords(uint64 newestRevision) const noexcept
{
    WorldDataRecords records;
    if (mPublished.Version == 0)
    {
        return records;
    }
    records.Version = mPublished.Version;
    records.FirstRevision = mPublished.FirstRevision;
    records.LastRevision = getLastRevision(newestRevision);
    records.LayoutKey = mPublished.LayoutKey;
    records.Stride = mPublished.Stride;
    records.Capacity = mPublished.Capacity;
    records.Bytes = mPublished.Bytes;
    records.Members = getPublishedMembers();
    records.ChangedRows = mPublished.ChangedRows;
    records.Removed = mPublished.Removed;
    records.IsExpanded = mPublished.IsExpanded;
    records.Elements = mPublished.Elements.Rows;
    records.ExtractedCount = mPublished.Elements.ExtractedCount;
    records.OmittedCount = mPublished.Elements.OmittedCount;
    records.RemovedElements = mPublished.RemovedElements;
    records.IsRemapped = mPublished.IsRemapped;
    return records;
}
} // namespace ludus::runtime::world_data::internal
