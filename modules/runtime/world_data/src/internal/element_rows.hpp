#pragma once

// Row identities of an expanded declaration: which kept element owns each row, which rows can be copied from
// the published version and which must be read again.

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/array.hpp>

#include <ludus/runtime/world_data/session.hpp>

#include "element_cache.hpp"
#include "extraction.hpp"

namespace ludus::runtime::world_data::internal
{
/// Row identities and counts of one version.
struct ElementVersion final
{
    /// Ascending by member.
    Array<WorldElementRow> Rows;
    usize ExtractedCount = 0;
    usize OmittedCount = 0;

    void Swap(ElementVersion& inoutOther) noexcept;
};

/// Candidate rows of one extraction. Its arrays keep their capacity between extractions.
struct ElementCandidate final
{
    /// Per member, its index in the published version or NO_ROW.
    Array<uint32> Previous;
    /// Per member, whether its rows must be read again.
    Array<uint8> IsDirty;
    ElementVersion Next;
    /// Per row to read, its member and the element within that member's source.
    Array<uint32> Members;
    Array<uint32> Elements;
    Array<WorldRemovedElement> Removed;
    /// Whether the matched entities or the counts differ from the published version.
    bool IsSummaryChanged = false;

    void Clear() noexcept;
};

/// Published and selected state that the rows are planned from.
struct ElementRowInput final
{
    const ElementDefinition& Definition;
    const ElementCache& Cache;
    /// Largest number of rows that the layout holds.
    usize Capacity = 0;
    BorrowedView<const WorldQueryMember> PreviousMembers;
    BorrowedView<const WorldQueryMember> Members;
    const ElementVersion& Published;
};

/// Rows of the replacement, in the form that the packer uses for every declaration.
struct ElementRowOutput final
{
    /// Rows to read, ascending.
    Array<uint32>& Rows;
    /// Per row, the published row to copy or NO_ROW.
    Array<uint32>& Origins;
    /// Whether any row belongs to another element or the count changed.
    bool& IsRemapped;
};

/// Match members with the published version by key.
/// @param areSame Whether both views are the same selection.
[[nodiscard]] bool MatchMembers(BorrowedView<const WorldQueryMember> previous,
                                BorrowedView<const WorldQueryMember> next,
                                bool areSame,
                                Array<uint32>& outPrevious) noexcept;

/// Compact the kept elements into rows and compare their owners with the published ones.
/// @param inoutCandidate Previous and IsDirty on input. The rest is replaced.
[[nodiscard]] WorldDataStatus PlanElementRows(const ElementRowInput& input,
                                              ElementCandidate& inoutCandidate,
                                              const ElementRowOutput& output,
                                              WorldDataError& outError) noexcept;

/// Write the Element columns of the rows to read.
void WriteElementLanes(const Definition& definition,
                       const ElementCache& cache,
                       const ElementCandidate& candidate,
                       Array<HostValue>& inoutValues) noexcept;
} // namespace ludus::runtime::world_data::internal
