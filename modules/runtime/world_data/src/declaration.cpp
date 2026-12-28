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

void Declaration::SetDefinition(const Definition& definition, uint64 revision) noexcept
{
    mDefinition = definition;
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
    return Fail(Error, WorldDataStatus::OutOfMemory, "Free memory and retry the World Data extraction");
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

const Array<WorldQueryMember>& Declaration::getPublishedMembers() const noexcept
{
    return mPublished.IsCollection == true ? mPublished.Elements : mIndex.Selection.Members;
}

// Merge the published and selected members, both in ascending key order. A row is copied when its entity
// kept its row data: no committed change marked it and its authored fields have the same revision.
bool Declaration::planSelectedRows(bool isEveryRowDirty) noexcept
{
    const Array<WorldQueryMember>& previous = getPublishedMembers();
    const Array<WorldQueryMember>& next =
        mDefinition.Producer.IsCollection == true ? Work.Elements : Work.Next.Selection.Members;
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
    const Index& index = Work.IsSelecting == true ? Work.Next : mIndex;
    if (mDefinition.Producer.IsCollection == true)
    {
        // A collection may reduce or expand the selection. Plan output rows only after evaluation.
        if (Work.Rows.TryResize(index.Selection.Members.GetSize()) == false)
        {
            return failMemory();
        }
        for (usize row = 0; row < Work.Rows.GetSize(); ++row)
        {
            Work.Rows[row] = static_cast<uint32>(row);
        }
    }
    else if ((Work.IsSelecting == true ? planSelectedRows(isEveryRowDirty) : planMarkedRows(isEveryRowDirty)) == false)
    {
        return failMemory();
    }
    const WorldDataStatus status = ReadRows(inoutSource,
                                            mDefinition,
                                            index.Selection.Members,
                                            Work.Rows,
                                            Work.IsReadingShared == true ? Work.Shared : mShared,
                                            Work.Values,
                                            Error);
    if (status != WorldDataStatus::Ready)
    {
        return status;
    }
    inoutCounters.RowVisits += Work.Rows.GetSize();
    if (mDefinition.Producer.IsCollection == false &&
        Work.Staged.TryResize(Work.Rows.GetSize() * mDefinition.Stride) == false)
    {
        return failMemory();
    }
    // From here later commits mark rows of the candidate's index.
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
    const Index& index = Work.IsSelecting == true ? Work.Next : mIndex;
    const bool hasEntity = mDefinition.Producer.IsCollection == false && result.Row < Work.Rows.GetSize();
    return Fail(Error,
                WorldDataStatus::InvalidValue,
                result.Repair,
                hasEntity == true ? index.Selection.Members[Work.Rows[result.Row]].Key.View() : std::string_view{});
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
    const bool isSameLayout =
        mPublished.LayoutKey == mDefinition.LayoutKey && mPublished.Capacity == mDefinition.Capacity;
    mPublished.IsCollection = mDefinition.Producer.IsCollection;
    if (Work.IsSelecting == true || mPublished.IsCollection == true)
    {
        assembleSelected();
        if (mPublished.IsCollection == true)
        {
            mPublished.Elements.Swap(Work.Elements);
        }
        if (Work.IsSelecting == true)
        {
            mIndex.Swap(Work.Next);
        }
    }
    else
    {
        patchMarked();
    }
    if (Work.IsReadingShared == true)
    {
        mShared.Swap(Work.Shared);
    }
    mPublished.FirstRevision = Work.Revision;
    if (isFirst == false && isSameLayout == true && Work.IsRemapped == false && Work.ChangedRows.GetSize() == 0)
    {
        ++inoutCounters.Unchanged;
        return false;
    }
    ++mPublished.Version;
    mPublished.LayoutKey = mDefinition.LayoutKey;
    mPublished.Stride = mDefinition.Stride;
    mPublished.Capacity = mDefinition.Capacity;
    mPublished.IsRemapped = isFirst == true || Work.IsRemapped == true;
    mPublished.ChangedRows.Swap(Work.ChangedRows);
    mPublished.Removed.Swap(Work.Removed);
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
    records.IsRemapped = mPublished.IsRemapped;
    return records;
}
} // namespace ludus::runtime::world_data::internal
