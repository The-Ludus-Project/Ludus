#pragma once

#include <ludus/foundation/base/compiler.h>
#include <ludus/foundation/base/types.h>

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/vector.hpp>

#include <ludus/content/content.h>
#include <ludus/content/world_cell_format/luwcm.h>

#include <string_view>

/// @file
/// Encoder, validating reader and comparison for LUWCM World cell manifests (Ludus::WorldCells).
///
/// The wire contract is ludus/content/world_cell_format/luwcm.h; the design is in
/// docs/architecture/world-partition.md, "Cooked cell manifest". The encoder runs
/// the reader's validation over its own output, so every manifest it accepts reads
/// back. Nothing here performs I/O or depends on host endianness.
namespace ludus::content::world_cells
{
using foundation::float64;
using foundation::int32;
using foundation::uint32;
using foundation::uint64;
using foundation::uint8;
using foundation::usize;

/// Result of a manifest encode, read, lookup or comparison.
enum class WorldCellStatus : uint8
{
    Ok,                 ///< The operation succeeded.
    InvalidArgument,    ///< A view or limit violates the API contract.
    Malformed,          ///< The manifest violates a rule of the format.
    UnsupportedVersion, ///< The manifest names a format version this reader does not implement.
    LimitExceeded,      ///< A count, string or byte size exceeds a format or configured limit.
    OutOfMemory,        ///< An allocation failed.
    InvalidHandle,      ///< The view is empty or an index is out of range.
    NotFound,           ///< No cell or object has the requested address or ID.
};

/// The rule a rejected manifest violates; names the table and field to repair.
enum class WorldCellIssue : uint8
{
    None,                ///< No problem.
    InputView,           ///< The input bytes or a description table is an invalid view.
    Size,                ///< The byte size is wrong for the header counts, or exceeds the byte limit.
    Magic,               ///< The magic bytes differ from LUWCM01.
    FormatVersion,       ///< The format version is not implemented.
    GeneratorVersion,    ///< The generator version is zero.
    Partition,           ///< The partition kind or version is zero, or a parameter is not finite.
    WorldId,             ///< The World ID names no string.
    Count,               ///< A table count exceeds its format limit.
    StringOrder,         ///< A string does not follow the previous one; Index names it.
    StringLength,        ///< A string is empty, too long, or leaves the string data; Index names it.
    CellOrder,           ///< A cell address does not follow the previous one in (Z, X) order; Index names it.
    CellBounds,          ///< A cell's bounds are empty, inverted or not finite; Index names it.
    CellEntries,         ///< A cell's entry run is empty or does not continue the previous one; Index names it.
    CellUses,            ///< A cell's use run does not continue the previous one; Index names it.
    CellBytes,           ///< A cell's byte totals differ from its dependency uses; Index names it.
    CellDependencies,    ///< A cell omits a dependency its entries need, or lists it too weakly; Index names it.
    ObjectOrder,         ///< An object ID names no string or does not follow the previous one; Index names it.
    ObjectResidency,     ///< An object's residency is unknown; Index names it.
    ObjectOwner,         ///< An object's owner cell contradicts its residency, or it has no Owned entry.
    ObjectAnchor,        ///< An object's anchor is absent, is not an anchor or has another owner; Index names it.
    ObjectReferences,    ///< An object's reference run does not continue the previous one; Index names it.
    ObjectUses,          ///< An object's use run does not continue the previous one; Index names it.
    ObjectBounds,        ///< An object's pivot or bounds are not finite, or are inverted; Index names it.
    EntryOrder,          ///< An entry's object does not follow the previous one in its cell; Index names the entry.
    EntryObject,         ///< An entry names an absent or always-loaded object; Index names the entry.
    EntryFlags,          ///< An entry's flags are zero or unknown; Index names the entry.
    EntryOwner,          ///< An entry's Owned flag contradicts the object's owner cell; Index names the entry.
    EntryClosure,        ///< An entry requires an object its cell does not hold; Index names the entry.
    ReferenceOrder,      ///< A reference does not follow the previous one of its object; Index names it.
    ReferenceKind,       ///< A reference's kind is unknown; Index names it.
    ReferenceTarget,     ///< A reference's relation, target ID and target object disagree; Index names it.
    ReferenceResidency,  ///< An always-loaded object requires an object that belongs to cells; Index names it.
    DependencyOrder,     ///< A dependency ID names no string or does not follow the previous one; Index names it.
    DependencyKind,      ///< A dependency's kind names no string; Index names it.
    ObjectUseDependency, ///< An object use names an absent dependency or repeats one; Index names the use.
    ObjectUseLevel,      ///< An object use's level is unknown; Index names the use.
    CellUseDependency,   ///< A cell use names an absent dependency or repeats one; Index names the use.
    CellUseLevel,        ///< A cell use's level is unknown; Index names the use.
    ContentDigest,       ///< The bytes differ from the manifest's own digest.
};

/// Failure detail without owned text.
struct WorldCellDiagnostic final
{
    WorldCellStatus Status = WorldCellStatus::Ok; ///< Same value as the returned status.
    WorldCellIssue Issue = WorldCellIssue::None;  ///< Violated rule; None on success.
    usize Index = 0;                              ///< Offending record, when Issue names one; otherwise zero.
};

/// How long an object stays loaded, and why.
// Holds the whole wire field, so validation sees every bit of an unknown value.
// NOLINTNEXTLINE(performance-enum-size)
enum class WorldCellResidency : uint32
{
    Cell = world_cell_format::RESIDENCY_CELL,            ///< Loaded with the cells that hold it.
    WorldWide = world_cell_format::RESIDENCY_WORLD_WIDE, ///< Always loaded: no bounded location, or whole-World state.
    Pinned = world_cell_format::RESIDENCY_PINNED,        ///< Always loaded: the author pinned it.
    /// Always loaded: an always-loaded object requires it.
    RequiredByAlwaysLoaded = world_cell_format::RESIDENCY_REQUIRED_BY_ALWAYS_LOADED,
};

/// How an object refers to another one.
// Holds the whole wire field, so validation sees every bit of an unknown value.
// NOLINTNEXTLINE(performance-enum-size)
enum class WorldCellReferenceKind : uint32
{
    Required = world_cell_format::REFERENCE_REQUIRED, ///< The target must be active whenever the object is.
    Symbolic = world_cell_format::REFERENCE_SYMBOLIC, ///< The target is in this World and may be inactive.
    External = world_cell_format::REFERENCE_EXTERNAL, ///< The target is outside this World; preserved unresolved.
};

/// Whether cell activation waits for a dependency.
// Holds the whole wire field, so validation sees every bit of an unknown value.
// NOLINTNEXTLINE(performance-enum-size)
enum class WorldCellDependencyLevel : uint32
{
    Required = world_cell_format::LEVEL_REQUIRED, ///< Activation waits for it.
    Optional = world_cell_format::LEVEL_OPTIONAL, ///< Activation does not wait for it.
};

/// @brief Signed address of one cell. Unique in a manifest; its geometry comes from the cell's bounds.
struct WorldCellAddress final
{
    int32 X = 0; ///< Address along X.
    int32 Z = 0; ///< Address along Z.

    /// Whether both coordinates match.
    [[nodiscard]] constexpr bool operator==(const WorldCellAddress&) const noexcept = default;
};

/// @brief Whether `left` orders before `right`: Z first, then X, signed.
[[nodiscard]] constexpr bool IsAddressBefore(const WorldCellAddress& left, const WorldCellAddress& right) noexcept
{
    if (left.Z != right.Z)
    {
        return left.Z < right.Z;
    }
    return left.X < right.X;
}

/// @brief Horizontal rectangle in metres, in the World root frame.
///
/// A cell's rectangle is half-open: it holds [Minimum, Maximum) on each axis. Object rectangles are closed.
struct WorldCellBounds final
{
    float64 MinimumX = 0.0; ///< Lowest X.
    float64 MinimumZ = 0.0; ///< Lowest Z.
    float64 MaximumX = 0.0; ///< Highest X.
    float64 MaximumZ = 0.0; ///< Highest Z.

    /// Whether every field matches.
    [[nodiscard]] constexpr bool operator==(const WorldCellBounds&) const noexcept = default;
};

/// @brief Names the strategy and configuration that addressed a manifest's cells.
struct WorldCellPartitionIdentity final
{
    uint32 Kind = 0;    ///< Nonzero strategy kind, for example world_cell_format::PARTITION_REGULAR_GRID.
    uint32 Version = 0; ///< Nonzero version of the strategy's addressing rules.
    /// Strategy-defined configuration; finite.
    foundation::StaticArray<float64, world_cell_format::PARTITION_PARAMETER_COUNT> Parameters{};
};

/// @brief One cell.
struct WorldCell final
{
    WorldCellAddress Address{}; ///< Unique signed address.
    WorldCellBounds Bounds{};   ///< Half-open bounds.
    uint32 FirstEntry = 0;      ///< Index of the cell's first entry.
    uint32 EntryCount = 0;      ///< Entries: the cell's complete activation set.
    uint32 FirstUse = 0;        ///< Index of the cell's first cell dependency use.
    uint32 UseCount = 0;        ///< Cell dependency uses.
    uint64 RequiredBytes = 0;   ///< Bytes of Required dependencies; the encoder computes it.
    uint64 OptionalBytes = 0;   ///< Bytes of Optional dependencies; the encoder computes it.
    Digest Identity{};          ///< Identity of the cell's content; the encoder computes it.
};

/// @brief One object. String fields are string table indices.
struct WorldCellObject final
{
    uint32 Id = 0;                                           ///< Persistent object ID.
    WorldCellResidency Residency = WorldCellResidency::Cell; ///< Residency and its reason.
    uint32 OwnerCell = world_cell_format::NO_INDEX;          ///< Owner cell index, or NO_INDEX when always loaded.
    uint32 Anchor = 0;                                       ///< Object index of the dependency group's anchor.
    uint32 FirstReference = 0;                               ///< Index of the object's first reference.
    uint32 ReferenceCount = 0;                               ///< References.
    uint32 FirstUse = 0;                                     ///< Index of the object's first object dependency use.
    uint32 UseCount = 0;                                     ///< Object dependency uses.
    math::Vector3d Pivot{};                                  ///< Pivot in metres, in the World root frame.
    math::Vector3d Minimum{};                                ///< Lowest corner of the bounds.
    math::Vector3d Maximum{};                                ///< Highest corner of the bounds, inclusive.
    Digest SourceDigest{};                                   ///< Identity of the object's authored state.
};

/// @brief Membership of one object in one cell.
struct WorldCellEntry final
{
    uint32 Object = 0; ///< Object index.
    uint32 Flags = 0;  ///< Nonzero combination of world_cell_format::ENTRY_FLAGS.
};

/// @brief One reference from an object. String fields are string table indices.
struct WorldCellReference final
{
    uint32 Relation = 0;                                            ///< Name of the referring field.
    uint32 Target = 0;                                              ///< ID of the target.
    WorldCellReferenceKind Kind = WorldCellReferenceKind::Required; ///< How the object depends on the target.
    uint32 Object = world_cell_format::NO_INDEX;                    ///< Target object index; NO_INDEX when external.
};

/// @brief One immutable content dependency. String fields are string table indices.
struct WorldCellDependency final
{
    uint32 Id = 0;    ///< Content ID.
    uint32 Kind = 0;  ///< Content kind.
    uint64 Bytes = 0; ///< Stored bytes.
    Digest Key{};     ///< Immutable content key.
};

/// @brief Use of a dependency by an object or a cell.
struct WorldCellDependencyUse final
{
    uint32 Dependency = 0;                                               ///< Dependency index.
    WorldCellDependencyLevel Level = WorldCellDependencyLevel::Required; ///< Whether activation waits for it.
};

/// @brief Manifest header fields other than the format version and table counts.
struct WorldCellManifestHeader final
{
    uint32 GeneratorVersion = 0;            ///< Nonzero cooker version.
    WorldCellPartitionIdentity Partition{}; ///< Strategy that addressed the cells.
    uint32 WorldId = 0;                     ///< String index of the World ID.
    uint64 AlwaysLoadedRequiredBytes = 0;   ///< Bytes of the always-loaded objects' Required dependencies.
    uint64 AlwaysLoadedOptionalBytes = 0;   ///< Bytes of the always-loaded objects' Optional dependencies.
    Digest AlwaysLoadedIdentity{};          ///< Identity of the always-loaded objects and their dependencies.
    Digest SourceDigest{};                  ///< Identity of every cook input.
    Digest ContentDigest{};                 ///< Digest of the manifest itself.
};

/// @brief Borrowed input to the encoder. The caller keeps every table alive during the call.
///
/// The tables follow the order the format declares. The encoder computes cell byte totals, cell
/// identities, the always-loaded totals and identity, and the content digest; the matching fields
/// of the input are ignored.
struct WorldCellManifestDescription final
{
    uint32 GeneratorVersion = 0;                                       ///< Nonzero cooker version.
    WorldCellPartitionIdentity Partition{};                            ///< Strategy that addressed the cells.
    uint32 WorldId = 0;                                                ///< String index of the World ID.
    Digest SourceDigest{};                                             ///< Identity of every cook input.
    foundation::BorrowedView<const std::string_view> Strings;          ///< Strings, strictly ascending bytes.
    foundation::BorrowedView<const WorldCell> Cells;                   ///< Cells in (Z, X) order.
    foundation::BorrowedView<const WorldCellObject> Objects;           ///< Objects, ID ascending.
    foundation::BorrowedView<const WorldCellEntry> Entries;            ///< Entries in cell runs.
    foundation::BorrowedView<const WorldCellReference> References;     ///< References in object runs.
    foundation::BorrowedView<const WorldCellDependency> Dependencies;  ///< Dependencies, ID ascending.
    foundation::BorrowedView<const WorldCellDependencyUse> ObjectUses; ///< Dependency uses in object runs.
    foundation::BorrowedView<const WorldCellDependencyUse> CellUses;   ///< Dependency uses in cell runs.
};

/// @brief Read-only view of a LUWCM manifest held in caller-owned bytes.
///
/// Records are decoded field by field on access; nothing is copied. Whoever owns
/// the bytes must keep them alive and unmodified while the view is used. Views are
/// trivially copyable and need no synchronization for concurrent reads. A
/// default-constructed view is empty and every lookup reports InvalidHandle.
class WorldCellManifestView final
{
public:
    /// Constructs an empty view.
    constexpr WorldCellManifestView() noexcept = default;

    /// Whether the view holds a validated manifest.
    [[nodiscard]] LUDUS_INLINE bool IsValid() const noexcept
    {
        return mBytesOrNull != nullptr;
    }
    /// Strings; zero when empty.
    [[nodiscard]] LUDUS_INLINE uint32 GetStringCount() const noexcept
    {
        return mStringCount;
    }
    /// Cells; zero when empty.
    [[nodiscard]] LUDUS_INLINE uint32 GetCellCount() const noexcept
    {
        return mCellCount;
    }
    /// Objects; zero when empty.
    [[nodiscard]] LUDUS_INLINE uint32 GetObjectCount() const noexcept
    {
        return mObjectCount;
    }
    /// Cell entries; zero when empty.
    [[nodiscard]] LUDUS_INLINE uint32 GetEntryCount() const noexcept
    {
        return mEntryCount;
    }
    /// References; zero when empty.
    [[nodiscard]] LUDUS_INLINE uint32 GetReferenceCount() const noexcept
    {
        return mReferenceCount;
    }
    /// Dependencies; zero when empty.
    [[nodiscard]] LUDUS_INLINE uint32 GetDependencyCount() const noexcept
    {
        return mDependencyCount;
    }
    /// Object dependency uses; zero when empty.
    [[nodiscard]] LUDUS_INLINE uint32 GetObjectUseCount() const noexcept
    {
        return mObjectUseCount;
    }
    /// Cell dependency uses; zero when empty.
    [[nodiscard]] LUDUS_INLINE uint32 GetCellUseCount() const noexcept
    {
        return mCellUseCount;
    }

    /// @brief Decodes the header.
    /// @return The header fields, or default values for an empty view.
    [[nodiscard]] WorldCellManifestHeader GetHeader() const noexcept;
    /// @brief Reads one string.
    /// @param index String index below GetStringCount().
    /// @return The string, borrowed from the manifest bytes; empty for an empty view or an out-of-range index.
    [[nodiscard]] std::string_view GetString(usize index) const noexcept;
    /// @brief Decodes one cell.
    /// @param index Cell index below GetCellCount().
    /// @param outCell Receives the cell; unchanged on failure.
    /// @return Ok, or InvalidHandle for an empty view or an out-of-range index.
    [[nodiscard]] WorldCellStatus TryGetCell(usize index, WorldCell& outCell) const noexcept;
    /// @brief Decodes one object.
    /// @param index Object index below GetObjectCount().
    /// @param outObject Receives the object; unchanged on failure.
    /// @return Ok, or InvalidHandle for an empty view or an out-of-range index.
    [[nodiscard]] WorldCellStatus TryGetObject(usize index, WorldCellObject& outObject) const noexcept;
    /// @brief Decodes one cell entry.
    /// @param index Entry index below GetEntryCount(); a cell's run is [FirstEntry, FirstEntry + EntryCount).
    /// @param outEntry Receives the entry; unchanged on failure.
    /// @return Ok, or InvalidHandle for an empty view or an out-of-range index.
    [[nodiscard]] WorldCellStatus TryGetEntry(usize index, WorldCellEntry& outEntry) const noexcept;
    /// @brief Decodes one reference.
    /// @param index Reference index below GetReferenceCount(); runs belong to objects.
    /// @param outReference Receives the reference; unchanged on failure.
    /// @return Ok, or InvalidHandle for an empty view or an out-of-range index.
    [[nodiscard]] WorldCellStatus TryGetReference(usize index, WorldCellReference& outReference) const noexcept;
    /// @brief Decodes one dependency.
    /// @param index Dependency index below GetDependencyCount().
    /// @param outDependency Receives the dependency; unchanged on failure.
    /// @return Ok, or InvalidHandle for an empty view or an out-of-range index.
    [[nodiscard]] WorldCellStatus TryGetDependency(usize index, WorldCellDependency& outDependency) const noexcept;
    /// @brief Decodes one object dependency use.
    /// @param index Use index below GetObjectUseCount(); runs belong to objects.
    /// @param outUse Receives the use; unchanged on failure.
    /// @return Ok, or InvalidHandle for an empty view or an out-of-range index.
    [[nodiscard]] WorldCellStatus TryGetObjectUse(usize index, WorldCellDependencyUse& outUse) const noexcept;
    /// @brief Decodes one cell dependency use.
    /// @param index Use index below GetCellUseCount(); runs belong to cells.
    /// @param outUse Receives the use; unchanged on failure.
    /// @return Ok, or InvalidHandle for an empty view or an out-of-range index.
    [[nodiscard]] WorldCellStatus TryGetCellUse(usize index, WorldCellDependencyUse& outUse) const noexcept;
    /// @brief Finds a cell by address with a binary search.
    /// @param address Cell address.
    /// @param outIndex Receives the cell index; unchanged on failure.
    /// @return Ok, NotFound, or InvalidHandle for an empty view.
    [[nodiscard]] WorldCellStatus TryFindCell(const WorldCellAddress& address, usize& outIndex) const noexcept;
    /// @brief Finds an object by persistent ID with a binary search.
    /// @param id Object ID.
    /// @param outIndex Receives the object index; unchanged on failure.
    /// @return Ok, NotFound, or InvalidHandle for an empty view.
    [[nodiscard]] WorldCellStatus TryFindObject(std::string_view id, usize& outIndex) const noexcept;

private:
    const uint8* mBytesOrNull = nullptr;
    uint32 mStringCount = 0;
    uint32 mCellCount = 0;
    uint32 mObjectCount = 0;
    uint32 mEntryCount = 0;
    uint32 mReferenceCount = 0;
    uint32 mDependencyCount = 0;
    uint32 mObjectUseCount = 0;
    uint32 mCellUseCount = 0;
    uint32 mStringBytes = 0;

    friend class WorldCellManifestAccess;
};

/// @brief Encodes a LUWCM manifest, computing its byte totals, identities and content digest.
///
/// The encoded bytes pass the reader's validation before they are published.
/// @param description Manifest tables; every view must be valid (an empty table may be empty).
/// @param outBytes Receives the manifest; unchanged on failure.
/// @param outDiagnostic Receives the status and, on failure, the violated rule and record index.
/// @return Ok, InvalidArgument, Malformed, LimitExceeded or OutOfMemory.
[[nodiscard]] WorldCellStatus WriteWorldCellManifest(const WorldCellManifestDescription& description,
                                                     foundation::Array<uint8>& outBytes,
                                                     WorldCellDiagnostic& outDiagnostic) noexcept;

/// @brief Validates a LUWCM manifest and binds a view to the caller's bytes.
///
/// The byte limit is checked before any field is read. Then every count, record, cross reference,
/// ordering and activation-set rule, and finally the content digest, is checked before the view
/// becomes visible. The digest detects damage; it does not authenticate the producer. Unaligned
/// input is supported and nothing is allocated.
/// @param bytes The complete manifest; trailing bytes are rejected. The caller keeps them alive and unmodified
/// while the view is used.
/// @param maximumBytes Byte ceiling, at most world_cell_format::MAX_MANIFEST_BYTES.
/// @param outView Receives the view on success; unchanged on failure.
/// @param outDiagnostic Receives the status and, on failure, the violated rule and record index.
/// @return Ok, InvalidArgument, Malformed, UnsupportedVersion or LimitExceeded.
[[nodiscard]] WorldCellStatus ReadWorldCellManifest(foundation::BorrowedView<const uint8> bytes,
                                                    usize maximumBytes,
                                                    WorldCellManifestView& outView,
                                                    WorldCellDiagnostic& outDiagnostic) noexcept;

/// How one cell differs between two manifests.
enum class WorldCellChangeKind : uint8
{
    Added,   ///< Only the next manifest holds the cell.
    Removed, ///< Only the previous manifest holds the cell.
    Changed, ///< Both hold the cell with different identities.
};

/// @brief One cell that differs between two manifests.
struct WorldCellChange final
{
    WorldCellAddress Address{};                              ///< Address of the cell.
    WorldCellChangeKind Kind = WorldCellChangeKind::Changed; ///< How it differs.
};

/// @brief Difference between two manifests, by cell identity.
struct WorldCellComparison final
{
    foundation::Array<WorldCellChange> Changes; ///< Differing cells in (Z, X) order.
    uint32 UnchangedCells = 0;                  ///< Cells with equal addresses and identities.
    bool IsAlwaysLoadedChanged = false;         ///< Whether the always-loaded sets differ.
};

/// @brief Compares two manifests cell by cell.
///
/// Cells of different partitions compare by address and identity like any others; an identity
/// covers the cell's bounds, so cells that merely share an address differ.
/// @param previous Earlier manifest; an empty view reports every cell of `next` as added.
/// @param next Later manifest; must be valid.
/// @param outComparison Receives the difference; unchanged on failure.
/// @return Ok, InvalidHandle for an empty `next`, or OutOfMemory.
[[nodiscard]] WorldCellStatus CompareWorldCellManifests(const WorldCellManifestView& previous,
                                                        const WorldCellManifestView& next,
                                                        WorldCellComparison& outComparison) noexcept;
} // namespace ludus::content::world_cells
