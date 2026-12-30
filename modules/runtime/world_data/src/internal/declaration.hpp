#pragma once

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/array.hpp>

#include <ludus/runtime/world_data/session.hpp>

#include "element_cache.hpp"
#include "element_rows.hpp"
#include "extraction.hpp"

namespace ludus::runtime::world_data::internal
{
/// Last complete published version.
struct Publication final
{
    uint64 Version = 0;
    uint64 FirstRevision = 0;
    WorldRecordKey LayoutKey;
    usize Stride = 0;
    usize Capacity = 0;
    Array<uint8> Bytes;
    /// Whether a producer collection made the rows. Their identities are then Collected.
    bool IsCollection = false;
    Array<content::identity_records::WorldQueryMember> Collected;
    Array<WorldDataRange> ChangedRows;
    Array<ResourceId> Removed;
    bool IsRemapped = false;
    bool IsExpanded = false;
    ElementVersion Elements;
    Array<WorldRemovedElement> RemovedElements;
};

/// Committed changes that no extraction has taken yet.
struct PendingWork final
{
    /// Select and read everything.
    bool IsFull = true;
    bool ShouldSelect = false;
    bool ShouldReadShared = false;
    /// Whether the schedule has not been told about this work.
    bool IsAnnounced = false;
    /// Whether to evaluate without a source change.
    bool ShouldRun = false;
    /// First revision with work, or zero. It survives a failed extraction.
    uint64 Since = 0;
    /// One flag per member of the newest index, and the flagged members. Without expansion they are the rows.
    Array<uint8> IsMarked;
    Array<uint32> Rows;

    /// Flag one row once. Falls back to full work when memory is exhausted.
    void MarkRow(usize row) noexcept;
    /// Unflag every row and hold rowCount flags. False when memory is exhausted.
    [[nodiscard]] bool ResetRows(usize rowCount) noexcept;
};

/// One extraction in progress. Its arrays keep their capacity between extractions.
struct Candidate final
{
    bool IsFull = false;
    bool IsSelecting = false;
    bool IsReadingShared = false;
    /// Whether Origins and Bytes replace the published rows. Otherwise Rows patch them.
    bool IsReplacing = false;
    uint64 Since = 0;
    uint64 Revision = 0;
    /// Members taken from the pending work, as members of the index that marked them.
    Array<uint32> Taken;
    Index Next;
    /// Keyed rows that a producer collection emitted, ascending.
    Array<content::identity_records::WorldQueryMember> Collected;
    Array<HostValue> Shared;
    /// Rows to read, ascending, in the candidate's version.
    Array<uint32> Rows;
    /// Planned expansion, when the declaration has one.
    ElementCandidate Elements;
    /// When replacing, the published row to copy for each new row, or NO_ROW for a row in Rows.
    Array<uint32> Origins;
    /// When replacing, the complete replacement.
    Array<uint8> Bytes;
    Array<HostValue> Values;
    /// Packed Rows.
    Array<uint8> Staged;
    Array<WorldDataRange> ChangedRows;
    Array<ResourceId> Removed;
    bool IsRemapped = false;
};

/// One declaration with its separately cached plan, membership, row mapping and packed shadow.
class Declaration final
{
public:
    /// Compile into a new, unpublished declaration. Discard it after a failure.
    [[nodiscard]] WorldDataStatus
    Compile(const WorldDataDeclaration& declaration, uint64 revision, WorldDataError& outError) noexcept;
    /// Adopt a compiled definition and schedule a full extraction at a revision.
    void SetDefinition(Definition&& definition, uint64 revision) noexcept;
    [[nodiscard]] LUDUS_INLINE const Definition& GetDefinition() const noexcept
    {
        return mDefinition;
    }

    /// Record a committed change. Returns whether it affects this declaration.
    bool Mark(const WorldChange& change, uint64 revision) noexcept;
    /// Require a full extraction.
    void MarkFull(uint64 revision) noexcept;

    /// Read the pending work from the source and stage every input of the next version, except the packed rows.
    [[nodiscard]] WorldDataStatus
    Gather(WorldDataSource& inoutSource, uint64 revision, WorldDataCounters& inoutCounters) noexcept;
    /// Pack the gathered rows on the calling thread.
    [[nodiscard]] WorldDataStatus Pack() noexcept;
    /// Record why packing failed.
    WorldDataStatus FailPack(const render_script_staging::WorldRecordResult& result) noexcept;
    /// Replace the published version if the candidate differs. Cannot fail.
    [[nodiscard]] bool Publish(WorldDataCounters& inoutCounters) noexcept;
    /// Drop the candidate and return its work to the pending set.
    void Restore() noexcept;

    /// Whether the published version represents a World revision.
    [[nodiscard]] bool Represents(uint64 revision, uint64 newestRevision) const noexcept;
    /// Read only after Represents confirms the declaration is current.
    [[nodiscard]] bool TryGetElementPose(const WorldElementSourceVersion& source,
                                         foundation::math::Affine3& outEntityToWorld) const noexcept;
    [[nodiscard]] WorldDataRecords GetRecords(uint64 newestRevision) const noexcept;

    [[nodiscard]] WorldDataStatus EncodeSnapshot(Array<uint8>& outBytes) noexcept;
    [[nodiscard]] WorldDataStatus FinishProducer(const render_callbacks::Status& status,
                                                 BorrowedView<const uint8> outputs) noexcept;
    render_callbacks::Executor* ExecutorOrNull = nullptr;
    uint64 ProducerRun = 0;

    PendingWork Pending;
    Candidate Work;
    WorldDataError Error;
    /// Whether a job owns the candidate's values and packed rows.
    bool IsRunning = false;

private:
    /// Entities, or collection rows, whose keys the published version reports.
    [[nodiscard]] const Array<content::identity_records::WorldQueryMember>& getPublishedMembers() const noexcept;
    [[nodiscard]] const Index& getNewestIndex() const noexcept;
    [[nodiscard]] uint64 getLastRevision(uint64 newestRevision) const noexcept;
    [[nodiscard]] WorldDataStatus failMemory() noexcept;
    [[nodiscard]] const Index& getCandidateIndex() const noexcept;
    /// Member behind each row to read.
    [[nodiscard]] BorrowedView<const uint32> getRowMembers() const noexcept;
    [[nodiscard]] WorldDataStatus
    expand(WorldDataSource& inoutSource, bool isEveryRowDirty, WorldDataCounters& inoutCounters) noexcept;
    [[nodiscard]] bool markDirtyMembers(bool isEveryRowDirty) noexcept;
    [[nodiscard]] bool findRemovedMembers() noexcept;
    [[nodiscard]] bool planSelectedRows(bool isEveryRowDirty) noexcept;
    [[nodiscard]] bool planMarkedRows(bool isEveryRowDirty) noexcept;
    [[nodiscard]] bool isSharedChanged() const noexcept;
    void assembleSelected() noexcept;
    void patchMarked() noexcept;

    Definition mDefinition;
    Index mIndex;
    Array<HostValue> mShared;
    ElementCache mElements;
    Publication mPublished;
};
} // namespace ludus::runtime::world_data::internal
