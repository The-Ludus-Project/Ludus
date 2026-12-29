#include "internal/element_rows.hpp"

#include <ludus/foundation/base/core.h>

#include "internal/failure.hpp"

namespace ludus::runtime::world_data::internal
{
namespace
{
template <typename ValueType>
void SwapValues(ValueType& inoutLeft, ValueType& inoutRight) noexcept
{
    const ValueType saved = inoutLeft;
    inoutLeft = inoutRight;
    inoutRight = saved;
}

/// First row of a member at or after a row, in rows that ascend by member.
[[nodiscard]] usize SkipToMember(const Array<WorldElementRow>& rows, usize row, usize member) noexcept
{
    while (row < rows.GetSize() && rows[row].Member < member)
    {
        ++row;
    }
    return row;
}

/// Record the published elements of one member that the new version does not keep.
/// @param sourceOrNull New elements of the member, or null when it no longer matches.
[[nodiscard]] bool AddRemoved(const ElementRowInput& input,
                              usize previousMember,
                              const SourceElements* sourceOrNull,
                              usize& inoutRow,
                              Array<WorldRemovedElement>& inoutRemoved) noexcept
{
    const Array<WorldElementRow>& rows = input.Published.Rows;
    inoutRow = SkipToMember(rows, inoutRow, previousMember);
    for (; inoutRow < rows.GetSize() && rows[inoutRow].Member == previousMember; ++inoutRow)
    {
        const Digest& key = rows[inoutRow].Key;
        const usize element = sourceOrNull == nullptr ? 0 : sourceOrNull->Find(key);
        const bool isKept =
            sourceOrNull != nullptr && element != sourceOrNull->Keys.GetSize() && sourceOrNull->IsKept[element] != 0;
        if (isKept == false &&
            inoutRemoved.TryAdd({ .Entity = input.PreviousMembers[previousMember].Key, .Key = key }) == false)
        {
            return false;
        }
    }
    return true;
}

[[nodiscard]] bool PlanRemoved(const ElementRowInput& input, ElementCandidate& inoutCandidate) noexcept
{
    usize row = 0;
    usize previous = 0;
    for (usize member = 0; member < input.Members.GetSize(); ++member)
    {
        const uint32 kept = inoutCandidate.Previous[member];
        if (kept == NO_ROW)
        {
            continue;
        }
        for (; previous < kept; ++previous)
        {
            if (AddRemoved(input, previous, nullptr, row, inoutCandidate.Removed) == false)
            {
                return false;
            }
        }
        // A clean source kept its elements.
        if (inoutCandidate.IsDirty[member] != 0 &&
            AddRemoved(input, previous, &input.Cache.GetSource(member), row, inoutCandidate.Removed) == false)
        {
            return false;
        }
        ++previous;
    }
    for (; previous < input.PreviousMembers.GetSize(); ++previous)
    {
        if (AddRemoved(input, previous, nullptr, row, inoutCandidate.Removed) == false)
        {
            return false;
        }
    }
    return true;
}

[[nodiscard]] bool IsSameOwner(const ElementRowInput& input,
                               const ElementCandidate& candidate,
                               const WorldElementRow& next,
                               usize row) noexcept
{
    return row < input.Published.Rows.GetSize() &&
           input.Published.Rows[row].Member == candidate.Previous[next.Member] &&
           input.Published.Rows[row].Key == next.Key;
}

[[nodiscard]] bool PlanMember(const ElementRowInput& input,
                              usize member,
                              usize& inoutPublishedRow,
                              ElementCandidate& inoutCandidate,
                              const ElementRowOutput& output) noexcept
{
    const SourceElements& source = input.Cache.GetSource(member);
    Array<WorldElementRow>& rows = inoutCandidate.Next.Rows;
    const bool isDirty = inoutCandidate.IsDirty[member] != 0;
    if (isDirty == false)
    {
        inoutPublishedRow = SkipToMember(input.Published.Rows, inoutPublishedRow, inoutCandidate.Previous[member]);
    }
    for (usize element = 0; element < source.Keys.GetSize(); ++element)
    {
        if (source.IsKept[element] == 0)
        {
            continue;
        }
        const usize row = rows.GetSize();
        const WorldElementRow next{ .Member = member, .Key = source.Keys[element] };
        output.IsRemapped = output.IsRemapped == true || IsSameOwner(input, inoutCandidate, next, row) == false;
        if (rows.TryAdd(next) == false ||
            output.Origins.TryAdd(isDirty == true ? NO_ROW : static_cast<uint32>(inoutPublishedRow++)) == false)
        {
            return false;
        }
        if (isDirty == true && (output.Rows.TryAdd(static_cast<uint32>(row)) == false ||
                                inoutCandidate.Members.TryAdd(static_cast<uint32>(member)) == false ||
                                inoutCandidate.Elements.TryAdd(static_cast<uint32>(element)) == false))
        {
            return false;
        }
    }
    return true;
}
} // namespace

void ElementVersion::Swap(ElementVersion& inoutOther) noexcept
{
    Rows.Swap(inoutOther.Rows);
    SwapValues(ExtractedCount, inoutOther.ExtractedCount);
    SwapValues(OmittedCount, inoutOther.OmittedCount);
}

void ElementCandidate::Clear() noexcept
{
    Next.Rows.Clear();
    Next.ExtractedCount = 0;
    Next.OmittedCount = 0;
    Members.Clear();
    Elements.Clear();
    Removed.Clear();
    IsSummaryChanged = false;
}

bool MatchMembers(BorrowedView<const WorldQueryMember> previous,
                  BorrowedView<const WorldQueryMember> next,
                  bool areSame,
                  Array<uint32>& outPrevious) noexcept
{
    outPrevious.Clear();
    if (outPrevious.TryResize(next.GetSize()) == false)
    {
        return false;
    }
    usize old = 0;
    for (usize member = 0; member < next.GetSize(); ++member)
    {
        if (areSame == true)
        {
            outPrevious[member] = static_cast<uint32>(member);
            continue;
        }
        while (old < previous.GetSize() && previous[old].Key.View() < next[member].Key.View())
        {
            ++old;
        }
        const bool isKept = old < previous.GetSize() && previous[old].Key.View() == next[member].Key.View();
        outPrevious[member] = isKept == true ? static_cast<uint32>(old++) : NO_ROW;
    }
    return true;
}

WorldDataStatus PlanElementRows(const ElementRowInput& input,
                                ElementCandidate& inoutCandidate,
                                const ElementRowOutput& output,
                                WorldDataError& outError) noexcept
{
    inoutCandidate.Clear();
    output.Origins.Clear();
    usize active = 0;
    for (usize member = 0; member < input.Members.GetSize(); ++member)
    {
        const SourceElements& source = input.Cache.GetSource(member);
        inoutCandidate.Next.ExtractedCount += source.Keys.GetSize();
        inoutCandidate.Next.OmittedCount += source.OmittedCount;
        for (const uint8 isKept : source.IsKept)
        {
            active += isKept;
        }
    }
    if (input.Definition.IsExactlyOne == true && active != 1)
    {
        return active == 0 ? Fail(outError,
                                  WorldDataStatus::Unresolved,
                                  "Pick one element. The filter keeps none, and the declaration needs exactly one")
                           : FailBound(outError,
                                       WorldDataStatus::Unresolved,
                                       {
                                           .Required = active,
                                           .What = "filtered elements",
                                           .Allowed = 1,
                                           .Repair = "Pick one element or narrow the filter",
                                       });
    }
    if (active > input.Capacity)
    {
        return FailBound(outError,
                         WorldDataStatus::Limit,
                         {
                             .Required = active,
                             .What = "filtered elements",
                             .Allowed = input.Capacity,
                             .Repair = "Narrow the selection or filter, or raise the record capacity",
                         });
    }
    usize publishedRow = 0;
    for (usize member = 0; member < input.Members.GetSize(); ++member)
    {
        if (PlanMember(input, member, publishedRow, inoutCandidate, output) == false)
        {
            return FailMemory(outError);
        }
    }
    const ElementVersion& next = inoutCandidate.Next;
    output.IsRemapped = output.IsRemapped == true || next.Rows.GetSize() != input.Published.Rows.GetSize();
    inoutCandidate.IsSummaryChanged = input.Members.GetSize() != input.PreviousMembers.GetSize() ||
                                      next.ExtractedCount != input.Published.ExtractedCount ||
                                      next.OmittedCount != input.Published.OmittedCount;
    for (const uint32 previous : inoutCandidate.Previous)
    {
        inoutCandidate.IsSummaryChanged = inoutCandidate.IsSummaryChanged == true || previous == NO_ROW;
    }
    return PlanRemoved(input, inoutCandidate) == true ? WorldDataStatus::Ready : FailMemory(outError);
}

void WriteElementLanes(const Definition& definition,
                       const ElementCache& cache,
                       const ElementCandidate& candidate,
                       Array<HostValue>& inoutValues) noexcept
{
    for (usize i = 0; i < candidate.Members.GetSize(); ++i)
    {
        const HostValue* element = cache.GetLanes(definition.Elements, candidate.Members[i]) +
                                   candidate.Elements[i] * definition.Elements.LaneCount;
        HostValue* lanes = inoutValues.GetData() + i * definition.RowWidth;
        for (usize column = 0; column < definition.ColumnCount; ++column)
        {
            const Column& target = definition.Columns[column];
            for (usize lane = 0; target.Kind == WorldDataColumnKind::Element && lane < target.Lanes; ++lane)
            {
                lanes[target.FirstLane + lane] = element[target.ElementLane + lane];
            }
        }
    }
}
} // namespace ludus::runtime::world_data::internal
