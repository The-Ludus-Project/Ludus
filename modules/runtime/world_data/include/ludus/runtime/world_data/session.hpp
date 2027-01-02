#pragma once

// Incremental World Data extraction (WD3) with optional element expansion (WD11). The design is in
// docs/architecture/render-graph-authoring.md#world-data-inputs and the host guide in
// docs/development/render-graph-world-data.md#refresh-world-data-after-world-transforms.

#include <ludus/foundation/base/borrowed_view.hpp>
#include <ludus/foundation/base/core.h>
#include <ludus/foundation/base/pointer.hpp>

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/math/transform.hpp>

#include <ludus/content/content.h>
#include <ludus/content/identity_records/world_query.h>
#include <ludus/runtime/render_callbacks/session.hpp>
#include <ludus/runtime/render_script_staging/world_record.hpp>
#include <ludus/runtime/render_variables/schedule.hpp>
#include <ludus/runtime/world_data/elements.hpp>
#include <ludus/runtime/world_data/source.hpp>

#include <string_view>

namespace ludus::runtime::world_data
{
/// Declarations in one session.
inline constexpr usize MAX_DECLARATIONS = 16;
/// Source columns in one declaration.
inline constexpr usize MAX_COLUMNS = 32;
/// Scene ancestors followed from one entity before extraction reports Limit.
inline constexpr usize MAX_PARENT_DEPTH = 1024;

/// Local evaluation expected by a scene input that shares a World-space element projection.
struct WorldElementSourceVersion final
{
    const WorldElementProvider& Provider; ///< Provider used by this declaration, borrowed for the lookup.
    usize Operation = 0;                  ///< Operation index in Provider.GetOperations().
    usize Member = 0;                     ///< Index in the current WorldDataRecords::Members.
    content::Digest Revision{};           ///< Local revision returned by Inspect for this source.
};

/// Where one source column reads its lanes.
enum class WorldDataColumnKind : uint8
{
    Property,      ///< A component property, passed through unchanged.
    PositionWorld, ///< Three lanes: presented World position. The input must declare unit `m` and space `World`.
    AxisXWorld,    ///< Three lanes: unit World direction of the entity's X axis. Declare space `World` and no unit.
    AxisYWorld,    ///< As AxisXWorld for the Y axis.
    AxisZWorld,    ///< As AxisXWorld for the Z axis.
    Element,       ///< A field of the extracted element. Property names the field.
};

/// One typed column and the World field behind it. Text is borrowed for the declaring call only.
struct WorldDataColumn final
{
    /// Name, type, lanes, unit and space that the record mapping checks.
    render_script_staging::WorldRecordInput Input{};
    /// Field kind. A pose column needs Float32 or Float64 and three lanes.
    WorldDataColumnKind Kind = WorldDataColumnKind::Property;
    /// Component ID for Property, otherwise empty.
    std::string_view Component = "";
    /// Property ID for Property, field name for Element, otherwise empty.
    std::string_view Property = "";
    /// Stable key of a shared entity, such as the light every row reads. Empty reads the row's own entity,
    /// which is the source entity of an extracted element. Leave it empty for Element.
    std::string_view Entity = "";
};

/// How project C++ transforms the declared columns.
enum class ExtractionMode : uint8
{
    Record,     ///< One result per dirty match, with the original key.
    Collection, ///< Evaluate all matches together and emit zero or more keyed elements.
};

/// Generated contract for a project C++ producer. All views are borrowed only during Activate or Replace.
struct WorldDataProducer final
{
    /// Digest announced by this producer's preview worker.
    std::string_view Digest;
    /// Per-match or whole-selection callback.
    ExtractionMode Mode{};
    /// Largest snapshot the adapter accepts.
    usize InputCapacity = 0;
    /// Maximum emitted records per invocation.
    usize OutputCapacity = 0;
    /// The only World reads available to project code.
    BorrowedView<const WorldDataColumn> Columns;
    /// Typed result columns supplied to the usual record mapping.
    BorrowedView<const render_script_staging::WorldRecordInput> Outputs;
};

/// Selection and packing of one record array.
struct WorldDataDeclaration final
{
    /// Selection. Keep the document behind Bindings alive and unchanged until Replace, Activate or destruction.
    content::identity_records::WorldQuery Query;
    /// Generated layout. Its capacity must hold the query's, the filtered elements of an expansion, or the bounded
    /// output of a producer collection.
    render_script_staging::WorldRecordLayout Layout;
    /// Source columns in mapping order.
    BorrowedView<const WorldDataColumn> Columns;
    /// Optional destination annotations, as in WorldRecordPlan::Compile.
    BorrowedView<const render_script_staging::WorldRecordMapping> Mappings;
    /// Rows from which packing may move to a WorldDataJobRunner. Zero always packs on the owner thread.
    usize DeferredRows = 0;
    /// Optional generated producer. Leave Columns empty when this supplies the reads. Custom packing
    /// completes on the owner thread after evaluation, independently of DeferredRows.
    const WorldDataProducer* ProducerOrNull = nullptr;
    /// Dedicated host executor for ProducerOrNull. Keep it alive until replacement, reactivation or
    /// destruction. A preview forwards deferred results to CompleteProducer on the owner thread.
    render_callbacks::Executor* ExecutorOrNull = nullptr;
    /// Optional expansion of each selected entity into elements. By default each entity is one row. Do not combine
    /// it with ProducerOrNull.
    WorldElementPlan Elements{};
};

/// What the host committed for one entity.
enum class WorldChangeKind : uint8
{
    /// The presented pose moved, through an edit, a tick or interpolation. Name only the entity that
    /// moved. Entities that inherit its pose follow automatically.
    Placement,
    /// Property values changed on a component that was already present.
    Component,
    /// The entity was added, removed or reparented, or it gained or lost a component or tag.
    Structure,
};

/// One committed World change. Text is borrowed for the Commit call only.
struct WorldChange final
{
    /// Stable key of the changed entity.
    std::string_view Entity = "";
    /// Kind of change.
    WorldChangeKind Kind = WorldChangeKind::Placement;
    /// Component that changed. Empty means any. A named Structure change skips declarations that do not
    /// use that component, so leave it empty for an added, removed or reparented entity.
    std::string_view Component = "";
};

/// Cause of a rejected declaration or a failed extraction.
struct WorldDataError final
{
    /// Ready when nothing failed.
    WorldDataStatus Status = WorldDataStatus::Ready;
    /// Declaration index.
    usize Declaration = 0;
    /// Entity that needs the repair, or empty.
    content::ResourceId Entity{};
    /// Element of Entity that needs the repair when HasElement is true.
    content::Digest Element{};
    /// Whether Element names an element.
    bool HasElement = false;
    /// Cause and next step.
    content::MessageText Message{};
};

/// Consecutive rows.
struct WorldDataRange final
{
    /// First row.
    usize First = 0;
    /// Number of rows, at least one.
    usize Count = 0;
};

/// One complete published version. Views stay valid until the session's next Present, Complete, CompleteProducer,
/// Replace or Activate, or until a capture that owns them changes.
struct WorldDataRecords final
{
    /// Zero before the first publication, then one higher per published change within an activation.
    uint64 Version = 0;
    /// Activation that published it. Never compare versions across activations.
    uint64 Activation = 0;
    /// First committed World revision these rows represent.
    uint64 FirstRevision = 0;
    /// Last committed World revision these rows represent.
    uint64 LastRevision = 0;
    /// Layout that packed the rows.
    render_script_staging::WorldRecordKey LayoutKey;
    /// Record size in bytes.
    usize Stride = 0;
    /// Declared maximum rows.
    usize Capacity = 0;
    /// Packed rows. Its size is the active count times Stride.
    BorrowedView<const uint8> Bytes;
    /// Matched entities in ascending key order. Without expansion these are the rows, and its size is the active
    /// count. The rows of a producer collection append '#' and eight lowercase hex digits for the local ID to the
    /// entity key, and SourceId still names the entity. A FieldRevision dates from the last selection, so compare
    /// Version or ChangedRows to detect later value changes.
    BorrowedView<const content::identity_records::WorldQueryMember> Members;
    /// Whether the version expands entities into elements. Its rows are then Elements instead of Members.
    bool IsExpanded = false;
    /// Identity of each row of an expanded version, by member and then in the provider's order.
    BorrowedView<const WorldElementRow> Elements;
    /// Elements extracted before filtering. Zero without expansion.
    usize ExtractedCount = 0;
    /// Parts that the operation left out. Zero proves nothing unless the operation can prove coverage.
    usize OmittedCount = 0;
    /// Rows whose bytes differ from version Version - 1, ascending and disjoint. Refresh in full from any other
    /// base.
    BorrowedView<const WorldDataRange> ChangedRows;
    /// Entities in version Version - 1 that this version no longer matches.
    BorrowedView<const content::ResourceId> Removed;
    /// Elements in version Version - 1 that this version no longer has, for any reason. Empty when either version
    /// has no expansion.
    BorrowedView<const WorldRemovedElement> RemovedElements;
    /// Whether any row now belongs to another entity or element. The active count can change only together with
    /// this flag.
    bool IsRemapped = false;

    /// Active row count.
    [[nodiscard]] LUDUS_INLINE usize GetActiveCount() const noexcept
    {
        return IsExpanded == true ? Elements.GetSize() : Members.GetSize();
    }
    /// Find the row of an entity in a version without expansion.
    /// @param key Stable key.
    /// @param outRow Row index, unchanged when the entity has no row.
    /// @return Whether the entity has a row. Always false for an expanded version, so use FindRows there.
    [[nodiscard]] bool FindRow(std::string_view key, usize& outRow) const noexcept;
    /// Find the consecutive rows of an entity.
    /// @param key Stable key.
    /// @param outRows Rows of the entity. Count is zero when all of its elements were filtered out or it has none.
    /// Unchanged when the entity does not match.
    /// @return Whether the entity matches the query.
    [[nodiscard]] bool FindRows(std::string_view key, WorldDataRange& outRows) const noexcept;
    /// Find the row of one element in an expanded version.
    /// @param element Source entity and element key.
    /// @param outRow Row index, unchanged when the element has no row.
    /// @return Whether the element has a row. False for an element that was removed or filtered out.
    /// @note Searches the source's rows one by one.
    [[nodiscard]] bool FindElement(const WorldElementId& element, usize& outRow) const noexcept;
};

/// Owned copy of one version, unaffected by later work in its session.
class WorldDataCapture final
{
public:
    /// Copy a version, including its identities and changes.
    /// @param records Published version from a session or another capture.
    /// @return False when memory is exhausted. The previous copy is then kept.
    [[nodiscard]] bool TryCopy(const WorldDataRecords& records) noexcept;
    /// The copied version, or an empty one with Version zero.
    [[nodiscard]] WorldDataRecords GetRecords() const noexcept;

private:
    WorldDataRecords mRecords;
    foundation::Array<uint8> mBytes;
    foundation::Array<content::identity_records::WorldQueryMember> mMembers;
    foundation::Array<WorldDataRange> mChangedRows;
    foundation::Array<content::ResourceId> mRemoved;
    foundation::Array<WorldElementRow> mElements;
    foundation::Array<WorldRemovedElement> mRemovedElements;
};

/// One packing job. It owns every input it reads, so a World edit cannot reach it.
class WorldDataJob
{
public:
    /// Pack the rows. Call it once per start, on any one thread.
    virtual void Execute() noexcept = 0;

protected:
    /// Owned by the session.
    ~WorldDataJob() = default;
};

/// Host adapter that runs packing jobs on a worker.
class WorldDataJobRunner
{
public:
    /// Start a job. Return true to accept it, then call WorldDataJob::Execute on a worker and
    /// WorldDataSession::Complete on the owner thread. Return false to pack on the owner thread now.
    /// @param inoutJob Job owned by the session. Keep the session alive until Complete.
    [[nodiscard]] virtual bool Start(WorldDataJob& inoutJob) noexcept = 0;

protected:
    /// Owned and destroyed by the host.
    ~WorldDataJobRunner() = default;
};

/// One view's request to draw.
struct WorldDataRender final
{
    /// Nonzero view identity, at most variables::MAX_VIEWS at once.
    uint64 View = 0;
    /// Increasing nonzero render serial of that view.
    uint64 Render = 0;
    /// World revision of the scene this render draws. Use WorldDataSession::GetRevision unless the host holds
    /// a frozen snapshot.
    uint64 Revision = 0;
};

/// Work since Activate. Compare two reads to measure one boundary.
struct WorldDataCounters final
{
    uint64 Selections = 0;         ///< World queries resolved.
    uint64 RowVisits = 0;          ///< Rows read from the source.
    uint64 PackedBytes = 0;        ///< Bytes encoded for visited rows.
    uint64 ChangedBytes = 0;       ///< Bytes in changed rows of published versions.
    uint64 Publications = 0;       ///< Published versions.
    uint64 Unchanged = 0;          ///< Extractions whose result matched the published version.
    uint64 Failures = 0;           ///< Failed extractions, failed jobs and cancellations.
    uint64 FineChanges = 0;        ///< Committed changes that affected a declaration, counted once for each.
    uint64 BroadInvalidations = 0; ///< Invalidate calls, counted once per declaration.
    uint64 Jobs = 0;               ///< Packing jobs started.
    uint64 Inspections = 0;        ///< Sources whose element revision was read.
    uint64 Expansions = 0;         ///< Sources whose elements were extracted.
    uint64 ExtractedElements = 0;  ///< Elements written by those extractions.
    uint64 PlacedElements = 0;     ///< Elements transformed to World space.
    uint64 FilteredElements = 0;   ///< Elements tested by a filter.
};

/// Presentation owner of World Data for one World activation.
///
/// A host commits World changes as they happen. After it resolves parents and interpolation it calls Present
/// once per presentation, then Prepare for each view. Only Present reads the source. Sessions share nothing,
/// so give the preview, Play and each World their own.
/// Use one owner thread. The source and the job runner must not call back into the session.
class WorldDataSession final
{
public:
    /// Construct an inactive session without allocating.
    WorldDataSession() noexcept;
    /// Release the activation.
    /// @pre HasJobs() is false.
    ~WorldDataSession() noexcept;
    /// Sessions own their published versions.
    WorldDataSession(const WorldDataSession&) = delete;
    /// Sessions own their published versions.
    WorldDataSession& operator=(const WorldDataSession&) = delete;

    /// Start a fresh activation for a World. Call it again when the host enters or re-enters a World.
    /// @param declarations One to MAX_DECLARATIONS declarations, compiled before the previous activation ends.
    /// @param inoutSource World adapter. Keep it alive until the next Activate or destruction.
    /// @param inoutRunnerOrNull Job adapter with the same lifetime, or null to pack on the owner thread.
    /// @param outError Reset on success. On failure names the declaration and repair.
    /// @return Ready, or InvalidPlan, Unsupported, Limit or OutOfMemory with the previous activation unchanged.
    [[nodiscard]] WorldDataStatus Activate(BorrowedView<const WorldDataDeclaration> declarations,
                                           WorldDataSource& inoutSource,
                                           WorldDataJobRunner* inoutRunnerOrNull,
                                           WorldDataError& outError) noexcept;
    /// Switch one declaration to another query, mapping or layout. The next Present extracts it in full.
    /// The previous version and its layout key stay published until then.
    /// @param declaration Index passed to Activate.
    /// @param replacement Complete new declaration.
    /// @param outError Reset on success. On failure names the repair.
    /// @return Ready, or a status of Activate with the accepted declaration unchanged.
    [[nodiscard]] WorldDataStatus
    Replace(usize declaration, const WorldDataDeclaration& replacement, WorldDataError& outError) noexcept;

    /// Commit World changes as one new revision. Extraction waits for Present, so repeated changes coalesce.
    /// @param changes Changes since the last commit, in any order. Empty is valid.
    /// @return Ready, Denied for an invalid view, Inactive, or Busy from a callback.
    [[nodiscard]] variables::Progress Commit(BorrowedView<const WorldChange> changes) noexcept;
    /// Commit a revision that may have changed anything, such as a reload. Every declaration selects and reads
    /// all rows at the next Present.
    [[nodiscard]] variables::Progress Invalidate() noexcept;
    /// Extract one declaration in full at the next Present, even when no change was committed.
    /// @param declaration Index passed to Activate.
    /// @return Ready, Denied for an unknown declaration, Inactive, or Busy from a callback.
    [[nodiscard]] variables::Progress Refresh(usize declaration) noexcept;
    /// Repeat a failed extraction at the next Present, for example after freeing memory.
    /// @param declaration Index passed to Activate.
    /// @return As Refresh. A declaration that has not failed is unchanged.
    [[nodiscard]] variables::Progress Retry(usize declaration) noexcept;

    /// Extract every affected declaration. Call after the host resolved this presentation's poses.
    /// @param frame Increasing presentation serial. A paused host keeps increasing it.
    /// @return Ready when every version represents the newest revision, Pending while a job runs, Blocked after
    /// a failure, Stale for a repeated or older serial, Inactive, or Busy from a callback.
    [[nodiscard]] variables::Progress Present(uint64 frame) noexcept;
    /// Admit one view's render. Reads nothing from the World.
    /// @param render View, serial and World revision.
    /// @return Ready, Reused for a serial that was already admitted, Pending or Blocked when a declaration
    /// has no version for that revision, or a Schedule::Prepare refusal.
    [[nodiscard]] variables::Progress Prepare(const WorldDataRender& render) noexcept;
    /// Forget a destroyed view.
    /// @param view Identity passed to Prepare.
    /// @return Ready, or Stale for an unknown view.
    [[nodiscard]] variables::Progress CloseView(uint64 view) noexcept;
    /// Report a job on the owner thread after Execute returned, or without Execute if the runner dropped it.
    /// @param inoutJob Job that the runner accepted. The session may reuse it afterwards.
    /// @return Ready after publication, Blocked when packing failed, or Stale for a job of a replaced
    /// declaration or an earlier activation. The last complete version survives Blocked and Stale.
    [[nodiscard]] variables::Progress Complete(WorldDataJob& inoutJob) noexcept;

    /// Deliver one deferred project evaluation. Borrow outputs only for this call. A fault or invalid
    /// result blocks publication and keeps the old records. Returns Stale for a cancelled or repeated run.
    [[nodiscard]] variables::Progress
    CompleteProducer(uint64 run, const render_callbacks::Status& status, BorrowedView<const uint8> outputs) noexcept;
    /// Stop this declaration's pending project evaluation and request a fresh snapshot at the next
    /// presentation. Returns Stale if there is no pending producer at this index.
    [[nodiscard]] variables::Progress CancelProducer(usize declaration) noexcept;

    /// Newest committed World revision. Activate starts at one.
    [[nodiscard]] uint64 GetRevision() const noexcept;
    /// Last complete version of one declaration, or an empty one with Version zero.
    /// @param declaration Index passed to Activate.
    [[nodiscard]] WorldDataRecords GetRecords(usize declaration) const noexcept;
    /// Recover the exact presentation pose used by an expanded member, including when it has no active rows.
    /// Call after Present on the owner thread. No World reads occur. Returns false and preserves outEntityToWorld
    /// for an unknown, stale, pending, failed or nonspatial declaration or a mismatched provider, member or revision.
    [[nodiscard]] bool TryGetElementPose(usize declaration,
                                         const WorldElementSourceVersion& source,
                                         foundation::math::Affine3& outEntityToWorld) const noexcept;
    /// Cause of the current failure. Ready after a successful extraction.
    /// @param declaration Index passed to Activate.
    [[nodiscard]] WorldDataError GetError(usize declaration) const noexcept;
    /// Work since Activate.
    [[nodiscard]] WorldDataCounters GetCounters() const noexcept;
    /// Whether a packing runner still owes a Complete, including jobs of earlier activations.
    /// Deferred producer evaluations are stopped automatically on replacement or destruction.
    [[nodiscard]] bool HasJobs() const noexcept;

private:
    /// @cond INTERNAL
    struct State;
    foundation::core::UniquePtr<State> mState;
    /// @endcond
};
} // namespace ludus::runtime::world_data
