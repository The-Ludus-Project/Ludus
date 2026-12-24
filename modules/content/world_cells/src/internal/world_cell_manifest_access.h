#pragma once

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/base/byte_order.hpp>
#include <ludus/foundation/containers/borrowed_view.hpp>

#include <ludus/content/world_cells/world_cells.h>

// LUWCM follows the LUFOL precedent (modules/content/foliage_pages): a tightly
// packed little-endian blob with derived field offsets, validated in full before
// a zero-copy view is exposed. The encoder writes the bytes and then runs the
// reader's structural pass over them, so their rules cannot drift. See
// docs/architecture/world-partition.md, "Cooked cell manifest".

namespace ludus::content::world_cells
{
/// Byte offsets of every table and the end of a manifest, derived from its counts.
struct ManifestLayout final
{
    usize Strings = 0;
    usize Cells = 0;
    usize Objects = 0;
    usize Entries = 0;
    usize References = 0;
    usize Dependencies = 0;
    usize ObjectUses = 0;
    usize CellUses = 0;
    usize StringData = 0;
    usize End = 0;
};

/// Table counts of one manifest.
struct ManifestCounts final
{
    usize Strings = 0;
    usize Cells = 0;
    usize Objects = 0;
    usize Entries = 0;
    usize References = 0;
    usize Dependencies = 0;
    usize ObjectUses = 0;
    usize CellUses = 0;
    usize StringBytes = 0;
};

/// Whether every count is within its format limit.
[[nodiscard]] bool AreCountsAdmitted(const ManifestCounts& counts) noexcept;

/// @pre AreCountsAdmitted(counts), so the 64-bit end cannot overflow.
[[nodiscard]] uint64 ComputeManifestBytes(const ManifestCounts& counts) noexcept;

/// @pre AreCountsAdmitted(counts) and ComputeManifestBytes(counts) fits usize.
[[nodiscard]] ManifestLayout MakeManifestLayout(const ManifestCounts& counts) noexcept;

template <typename ValueType>
[[nodiscard]] ValueType ReadField(const uint8* bytes, usize offset) noexcept
{
    ValueType value{};
    const foundation::BorrowedView<const uint8> field{bytes + offset, sizeof(ValueType)};
    [[maybe_unused]] const bool isRead = foundation::TryReadLittleEndian(field, value);
    LUDUS_ASSERT(isRead == true);
    return value;
}

template <typename ValueType>
void WriteField(uint8* bytes, usize offset, ValueType value) noexcept
{
    const foundation::BorrowedView<uint8> field{bytes + offset, sizeof(ValueType)};
    [[maybe_unused]] const bool isWritten = foundation::TryWriteLittleEndian(value, field);
    LUDUS_ASSERT(isWritten == true);
}

[[nodiscard]] Digest ReadDigest(const uint8* bytes, usize offset) noexcept;
void WriteDigest(uint8* bytes, usize offset, const Digest& digest) noexcept;
void WriteFloat64(uint8* bytes, usize offset, float64 value) noexcept;

/// Builds views and decodes records of bytes whose counts and size were already checked.
class WorldCellManifestAccess final
{
public:
    /// Reads the counts from a header. @pre `bytes` holds HEADER_BYTES.
    [[nodiscard]] static ManifestCounts ReadCounts(const uint8* bytes) noexcept;
    /// @pre `counts` are admitted and `bytes` holds their complete layout.
    [[nodiscard]] static WorldCellManifestView MakeView(const uint8* bytes, const ManifestCounts& counts) noexcept;
    [[nodiscard]] static ManifestCounts GetCounts(const WorldCellManifestView& view) noexcept;
    [[nodiscard]] static ManifestLayout GetLayout(const WorldCellManifestView& view) noexcept;
    /// String records of a view with admitted counts.
    [[nodiscard]] static const uint8* GetStringRecords(const WorldCellManifestView& view) noexcept;
};

/// Decodes a record of a valid view. @pre `index` is below the table's count.
[[nodiscard]] WorldCell GetCell(const WorldCellManifestView& view, usize index) noexcept;
[[nodiscard]] WorldCellObject GetObject(const WorldCellManifestView& view, usize index) noexcept;
[[nodiscard]] WorldCellEntry GetEntry(const WorldCellManifestView& view, usize index) noexcept;
[[nodiscard]] WorldCellReference GetReference(const WorldCellManifestView& view, usize index) noexcept;
[[nodiscard]] WorldCellDependency GetDependency(const WorldCellManifestView& view, usize index) noexcept;
[[nodiscard]] WorldCellDependencyUse GetObjectUse(const WorldCellManifestView& view, usize index) noexcept;
[[nodiscard]] WorldCellDependencyUse GetCellUse(const WorldCellManifestView& view, usize index) noexcept;

/// Whether an object loads with cells rather than always.
[[nodiscard]] LUDUS_INLINE bool IsCellObject(const WorldCellObject& object) noexcept
{
    return object.Residency == WorldCellResidency::Cell;
}

[[nodiscard]] LUDUS_INLINE WorldCellStatus Fail(WorldCellDiagnostic& outDiagnostic,
                                                WorldCellStatus status,
                                                WorldCellIssue issue,
                                                usize index = 0) noexcept
{
    outDiagnostic = { .Status = status, .Issue = issue, .Index = index };
    return status;
}

/// Checks every rule except byte totals and the content digest, which the encoder fills in afterwards.
[[nodiscard]] WorldCellStatus ValidateManifestStructure(foundation::BorrowedView<const uint8> bytes,
                                                        usize maximumBytes,
                                                        WorldCellManifestView& outView,
                                                        WorldCellDiagnostic& outDiagnostic) noexcept;

/// Adds up a cell's dependency uses. @return False when a total exceeds 64 bits.
[[nodiscard]] bool TryComputeCellBytes(const WorldCellManifestView& view,
                                       const WorldCell& cell,
                                       uint64& outRequiredBytes,
                                       uint64& outOptionalBytes) noexcept;

/// Digest over every byte except the content digest field itself. @pre `bytes` holds at least HEADER_BYTES.
[[nodiscard]] Digest ComputeContentDigest(foundation::BorrowedView<const uint8> bytes) noexcept;
} // namespace ludus::content::world_cells
