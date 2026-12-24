#include "internal/world_cell_manifest_access.h"

#include <ludus/foundation/base/checked_integer.hpp>

#include <string_view>

namespace ludus::content::world_cells
{
namespace format = world_cell_format;

namespace
{
/// Domain tag of version 1 cell identities.
constexpr std::string_view CELL_IDENTITY_DOMAIN = "ludus.world-cell.v1";
/// Domain tag of version 1 always-loaded identities.
constexpr std::string_view ALWAYS_LOADED_IDENTITY_DOMAIN = "ludus.world-always-loaded.v1";
/// Values below this mark how strongly the always-loaded set uses a dependency.
constexpr uint8 USE_NONE = 0;
constexpr uint8 USE_OPTIONAL = 1;
constexpr uint8 USE_REQUIRED = 2;

/// Hashes typed values: fixed-width little-endian numbers and length-prefixed strings, so the
/// value sequence determines the digest.
class IdentityHasher final
{
public:
    explicit IdentityHasher(std::string_view domain) noexcept
    {
        AddString(domain);
    }
    void AddUint32(uint32 value) noexcept
    {
        uint8 bytes[sizeof(uint32)]{};
        WriteField(bytes, 0, value);
        addBytes(bytes, sizeof(bytes));
    }
    void AddUint64(uint64 value) noexcept
    {
        uint8 bytes[sizeof(uint64)]{};
        WriteField(bytes, 0, value);
        addBytes(bytes, sizeof(bytes));
    }
    void AddFloat64(float64 value) noexcept
    {
        uint8 bytes[sizeof(float64)]{};
        WriteFloat64(bytes, 0, value);
        addBytes(bytes, sizeof(bytes));
    }
    void AddPosition(const math::Vector3d& value) noexcept
    {
        AddFloat64(value.X);
        AddFloat64(value.Y);
        AddFloat64(value.Z);
    }
    void AddDigest(const Digest& value) noexcept
    {
        addBytes(value.Data, format::DIGEST_BYTES);
    }
    void AddString(std::string_view value) noexcept
    {
        AddUint32(static_cast<uint32>(value.size()));
        addBytes(reinterpret_cast<const uint8*>(value.data()), value.size());
    }
    [[nodiscard]] Digest Finish() const noexcept
    {
        return mHasher.Finish();
    }

private:
    void addBytes(const uint8* bytes, usize count) noexcept
    {
        // An identity covers part of one admitted manifest, far below SHA-256's length limit.
        [[maybe_unused]] const bool isAdded = mHasher.Add({bytes, count});
        LUDUS_ASSERT(isAdded == true);
    }

    Hasher mHasher;
};

void AddDependency(const WorldCellManifestView& view,
                   uint32 index,
                   WorldCellDependencyLevel level,
                   IdentityHasher& inoutHasher) noexcept
{
    const WorldCellDependency dependency = GetDependency(view, index);
    inoutHasher.AddString(view.GetString(dependency.Id));
    inoutHasher.AddString(view.GetString(dependency.Kind));
    inoutHasher.AddUint64(dependency.Bytes);
    inoutHasher.AddDigest(dependency.Key);
    inoutHasher.AddUint32(static_cast<uint32>(level));
}

/// Adds an object by ID and content. Table indices and owner cells of other objects stay out, so
/// that an edit elsewhere keeps the identity.
void AddObject(const WorldCellManifestView& view, const WorldCellObject& object, IdentityHasher& inoutHasher) noexcept
{
    inoutHasher.AddString(view.GetString(object.Id));
    inoutHasher.AddUint32(static_cast<uint32>(object.Residency));
    inoutHasher.AddString(view.GetString(GetObject(view, object.Anchor).Id));
    inoutHasher.AddPosition(object.Pivot);
    inoutHasher.AddPosition(object.Minimum);
    inoutHasher.AddPosition(object.Maximum);
    inoutHasher.AddDigest(object.SourceDigest);
    inoutHasher.AddUint32(object.ReferenceCount);
    for (usize i = 0; i < object.ReferenceCount; ++i)
    {
        const WorldCellReference reference = GetReference(view, object.FirstReference + i);
        inoutHasher.AddString(view.GetString(reference.Relation));
        inoutHasher.AddString(view.GetString(reference.Target));
        inoutHasher.AddUint32(static_cast<uint32>(reference.Kind));
    }
    inoutHasher.AddUint32(object.UseCount);
    for (usize i = 0; i < object.UseCount; ++i)
    {
        const WorldCellDependencyUse use = GetObjectUse(view, object.FirstUse + i);
        inoutHasher.AddString(view.GetString(GetDependency(view, use.Dependency).Id));
        inoutHasher.AddUint32(static_cast<uint32>(use.Level));
    }
}

Digest ComputeCellIdentity(const WorldCellManifestView& view, const WorldCell& cell) noexcept
{
    IdentityHasher hasher(CELL_IDENTITY_DOMAIN);
    hasher.AddUint32(static_cast<uint32>(cell.Address.X));
    hasher.AddUint32(static_cast<uint32>(cell.Address.Z));
    hasher.AddFloat64(cell.Bounds.MinimumX);
    hasher.AddFloat64(cell.Bounds.MinimumZ);
    hasher.AddFloat64(cell.Bounds.MaximumX);
    hasher.AddFloat64(cell.Bounds.MaximumZ);
    hasher.AddUint32(cell.EntryCount);
    for (usize i = 0; i < cell.EntryCount; ++i)
    {
        const WorldCellEntry entry = GetEntry(view, cell.FirstEntry + i);
        hasher.AddUint32(entry.Flags);
        AddObject(view, GetObject(view, entry.Object), hasher);
    }
    hasher.AddUint32(cell.UseCount);
    for (usize i = 0; i < cell.UseCount; ++i)
    {
        const WorldCellDependencyUse use = GetCellUse(view, cell.FirstUse + i);
        AddDependency(view, use.Dependency, use.Level, hasher);
    }
    return hasher.Finish();
}

/// Computes the header's always-loaded totals and identity into `inoutBytes`, which `view` reads.
WorldCellStatus
WriteAlwaysLoaded(const WorldCellManifestView& view, uint8* inoutBytes, WorldCellDiagnostic& outDiagnostic) noexcept
{
    foundation::Array<uint8> uses;
    if (uses.TryResize(view.GetDependencyCount()) == false)
    {
        return Fail(outDiagnostic, WorldCellStatus::OutOfMemory, WorldCellIssue::None);
    }
    IdentityHasher hasher(ALWAYS_LOADED_IDENTITY_DOMAIN);
    for (usize i = 0; i < view.GetObjectCount(); ++i)
    {
        const WorldCellObject object = GetObject(view, i);
        if (IsCellObject(object) == true)
        {
            continue;
        }
        AddObject(view, object, hasher);
        for (usize j = 0; j < object.UseCount; ++j)
        {
            const WorldCellDependencyUse use = GetObjectUse(view, object.FirstUse + j);
            const uint8 strength = use.Level == WorldCellDependencyLevel::Required ? USE_REQUIRED : USE_OPTIONAL;
            uint8& strongest = uses[use.Dependency];
            strongest = strongest < strength ? strength : strongest;
        }
    }
    uint64 requiredBytes = 0;
    uint64 optionalBytes = 0;
    for (usize i = 0; i < uses.GetSize(); ++i)
    {
        if (uses[i] == USE_NONE)
        {
            continue;
        }
        const bool isRequired = uses[i] == USE_REQUIRED;
        uint64& total = isRequired == true ? requiredBytes : optionalBytes;
        if (foundation::TryAdd(total, GetDependency(view, i).Bytes, total) == false)
        {
            return Fail(outDiagnostic, WorldCellStatus::LimitExceeded, WorldCellIssue::CellBytes);
        }
        AddDependency(view,
                      static_cast<uint32>(i),
                      isRequired == true ? WorldCellDependencyLevel::Required : WorldCellDependencyLevel::Optional,
                      hasher);
    }
    WriteField(inoutBytes, format::ALWAYS_LOADED_REQUIRED_BYTES_OFFSET, requiredBytes);
    WriteField(inoutBytes, format::ALWAYS_LOADED_OPTIONAL_BYTES_OFFSET, optionalBytes);
    WriteDigest(inoutBytes, format::ALWAYS_LOADED_IDENTITY_OFFSET, hasher.Finish());
    return WorldCellStatus::Ok;
}

/// Computes every cell's totals and identity into `inoutBytes`, which `view` reads.
WorldCellStatus
WriteCellResults(const WorldCellManifestView& view, uint8* inoutBytes, WorldCellDiagnostic& outDiagnostic) noexcept
{
    const usize table = WorldCellManifestAccess::GetLayout(view).Cells;
    for (usize i = 0; i < view.GetCellCount(); ++i)
    {
        const WorldCell cell = GetCell(view, i);
        uint64 requiredBytes = 0;
        uint64 optionalBytes = 0;
        if (TryComputeCellBytes(view, cell, requiredBytes, optionalBytes) == false)
        {
            return Fail(outDiagnostic, WorldCellStatus::LimitExceeded, WorldCellIssue::CellBytes, i);
        }
        uint8* record = inoutBytes + table + i * format::CELL_RECORD_BYTES;
        WriteField(record, format::CELL_REQUIRED_BYTES_FIELD, requiredBytes);
        WriteField(record, format::CELL_OPTIONAL_BYTES_FIELD, optionalBytes);
        WriteDigest(record, format::CELL_IDENTITY_FIELD, ComputeCellIdentity(view, cell));
    }
    return WorldCellStatus::Ok;
}

void EncodePosition(uint8* record, usize offset, const math::Vector3d& position) noexcept
{
    WriteFloat64(record, offset, position.X);
    WriteFloat64(record, offset + sizeof(float64), position.Y);
    WriteFloat64(record, offset + 2 * sizeof(float64), position.Z);
}

void EncodeHeader(uint8* bytes, const WorldCellManifestDescription& description, const ManifestCounts& counts) noexcept
{
    for (usize i = 0; i < format::MAGIC.size(); ++i)
    {
        bytes[format::MAGIC_OFFSET + i] = static_cast<uint8>(format::MAGIC[i]);
    }
    WriteField(bytes, format::FORMAT_VERSION_OFFSET, format::CURRENT_FORMAT_VERSION);
    WriteField(bytes, format::GENERATOR_VERSION_OFFSET, description.GeneratorVersion);
    WriteField(bytes, format::PARTITION_KIND_OFFSET, description.Partition.Kind);
    WriteField(bytes, format::PARTITION_VERSION_OFFSET, description.Partition.Version);
    for (usize i = 0; i < format::PARTITION_PARAMETER_COUNT; ++i)
    {
        WriteFloat64(bytes,
                     format::PARTITION_PARAMETERS_OFFSET + i * sizeof(float64),
                     description.Partition.Parameters[i]);
    }
    WriteField(bytes, format::WORLD_ID_OFFSET, description.WorldId);
    // Admitted counts are at most the format limits, so they fit uint32.
    WriteField(bytes, format::STRING_COUNT_OFFSET, static_cast<uint32>(counts.Strings));
    WriteField(bytes, format::CELL_COUNT_OFFSET, static_cast<uint32>(counts.Cells));
    WriteField(bytes, format::OBJECT_COUNT_OFFSET, static_cast<uint32>(counts.Objects));
    WriteField(bytes, format::ENTRY_COUNT_OFFSET, static_cast<uint32>(counts.Entries));
    WriteField(bytes, format::REFERENCE_COUNT_OFFSET, static_cast<uint32>(counts.References));
    WriteField(bytes, format::DEPENDENCY_COUNT_OFFSET, static_cast<uint32>(counts.Dependencies));
    WriteField(bytes, format::OBJECT_USE_COUNT_OFFSET, static_cast<uint32>(counts.ObjectUses));
    WriteField(bytes, format::CELL_USE_COUNT_OFFSET, static_cast<uint32>(counts.CellUses));
    WriteField(bytes, format::STRING_BYTES_OFFSET, static_cast<uint32>(counts.StringBytes));
    WriteDigest(bytes, format::SOURCE_DIGEST_OFFSET, description.SourceDigest);
}

void EncodeCell(uint8* record, const WorldCell& cell) noexcept
{
    WriteField(record, format::CELL_X_FIELD, static_cast<uint32>(cell.Address.X));
    WriteField(record, format::CELL_Z_FIELD, static_cast<uint32>(cell.Address.Z));
    WriteFloat64(record, format::CELL_MINIMUM_X_FIELD, cell.Bounds.MinimumX);
    WriteFloat64(record, format::CELL_MINIMUM_Z_FIELD, cell.Bounds.MinimumZ);
    WriteFloat64(record, format::CELL_MAXIMUM_X_FIELD, cell.Bounds.MaximumX);
    WriteFloat64(record, format::CELL_MAXIMUM_Z_FIELD, cell.Bounds.MaximumZ);
    WriteField(record, format::CELL_FIRST_ENTRY_FIELD, cell.FirstEntry);
    WriteField(record, format::CELL_ENTRY_COUNT_FIELD, cell.EntryCount);
    WriteField(record, format::CELL_FIRST_USE_FIELD, cell.FirstUse);
    WriteField(record, format::CELL_USE_COUNT_FIELD, cell.UseCount);
}

void EncodeObject(uint8* record, const WorldCellObject& object) noexcept
{
    WriteField(record, format::OBJECT_ID_FIELD, object.Id);
    WriteField(record, format::OBJECT_RESIDENCY_FIELD, static_cast<uint32>(object.Residency));
    WriteField(record, format::OBJECT_OWNER_CELL_FIELD, object.OwnerCell);
    WriteField(record, format::OBJECT_ANCHOR_FIELD, object.Anchor);
    WriteField(record, format::OBJECT_FIRST_REFERENCE_FIELD, object.FirstReference);
    WriteField(record, format::OBJECT_REFERENCE_COUNT_FIELD, object.ReferenceCount);
    WriteField(record, format::OBJECT_FIRST_USE_FIELD, object.FirstUse);
    WriteField(record, format::OBJECT_USE_COUNT_FIELD, object.UseCount);
    EncodePosition(record, format::OBJECT_PIVOT_FIELD, object.Pivot);
    EncodePosition(record, format::OBJECT_MINIMUM_FIELD, object.Minimum);
    EncodePosition(record, format::OBJECT_MAXIMUM_FIELD, object.Maximum);
    WriteDigest(record, format::OBJECT_SOURCE_DIGEST_FIELD, object.SourceDigest);
}

void EncodeUse(uint8* record, const WorldCellDependencyUse& use) noexcept
{
    WriteField(record, format::USE_DEPENDENCY_FIELD, use.Dependency);
    WriteField(record, format::USE_LEVEL_FIELD, static_cast<uint32>(use.Level));
}

void EncodeStrings(uint8* bytes, const ManifestLayout& layout, const WorldCellManifestDescription& description) noexcept
{
    usize end = 0;
    for (usize i = 0; i < description.Strings.GetSize(); ++i)
    {
        const std::string_view value = description.Strings[i];
        for (usize j = 0; j < value.size(); ++j)
        {
            bytes[layout.StringData + end + j] = static_cast<uint8>(value[j]);
        }
        end += value.size();
        WriteField(bytes,
                   layout.Strings + i * format::STRING_RECORD_BYTES + format::STRING_END_FIELD,
                   static_cast<uint32>(end));
    }
}

void EncodeTables(uint8* bytes, const ManifestLayout& layout, const WorldCellManifestDescription& description) noexcept
{
    EncodeStrings(bytes, layout, description);
    for (usize i = 0; i < description.Cells.GetSize(); ++i)
    {
        EncodeCell(bytes + layout.Cells + i * format::CELL_RECORD_BYTES, description.Cells[i]);
    }
    for (usize i = 0; i < description.Objects.GetSize(); ++i)
    {
        EncodeObject(bytes + layout.Objects + i * format::OBJECT_RECORD_BYTES, description.Objects[i]);
    }
    for (usize i = 0; i < description.Entries.GetSize(); ++i)
    {
        uint8* record = bytes + layout.Entries + i * format::ENTRY_RECORD_BYTES;
        WriteField(record, format::ENTRY_OBJECT_FIELD, description.Entries[i].Object);
        WriteField(record, format::ENTRY_FLAGS_FIELD, description.Entries[i].Flags);
    }
    for (usize i = 0; i < description.References.GetSize(); ++i)
    {
        const WorldCellReference& reference = description.References[i];
        uint8* record = bytes + layout.References + i * format::REFERENCE_RECORD_BYTES;
        WriteField(record, format::REFERENCE_RELATION_FIELD, reference.Relation);
        WriteField(record, format::REFERENCE_TARGET_FIELD, reference.Target);
        WriteField(record, format::REFERENCE_KIND_FIELD, static_cast<uint32>(reference.Kind));
        WriteField(record, format::REFERENCE_OBJECT_FIELD, reference.Object);
    }
    for (usize i = 0; i < description.Dependencies.GetSize(); ++i)
    {
        const WorldCellDependency& dependency = description.Dependencies[i];
        uint8* record = bytes + layout.Dependencies + i * format::DEPENDENCY_RECORD_BYTES;
        WriteField(record, format::DEPENDENCY_ID_FIELD, dependency.Id);
        WriteField(record, format::DEPENDENCY_KIND_FIELD, dependency.Kind);
        WriteField(record, format::DEPENDENCY_BYTES_FIELD, dependency.Bytes);
        WriteDigest(record, format::DEPENDENCY_KEY_FIELD, dependency.Key);
    }
    for (usize i = 0; i < description.ObjectUses.GetSize(); ++i)
    {
        EncodeUse(bytes + layout.ObjectUses + i * format::USE_RECORD_BYTES, description.ObjectUses[i]);
    }
    for (usize i = 0; i < description.CellUses.GetSize(); ++i)
    {
        EncodeUse(bytes + layout.CellUses + i * format::USE_RECORD_BYTES, description.CellUses[i]);
    }
}

bool AreViewsValid(const WorldCellManifestDescription& description) noexcept
{
    return description.Strings.IsValid() == true && description.Cells.IsValid() == true &&
           description.Objects.IsValid() == true && description.Entries.IsValid() == true &&
           description.References.IsValid() == true && description.Dependencies.IsValid() == true &&
           description.ObjectUses.IsValid() == true && description.CellUses.IsValid() == true;
}
} // namespace

WorldCellStatus WriteWorldCellManifest(const WorldCellManifestDescription& description,
                                       foundation::Array<uint8>& outBytes,
                                       WorldCellDiagnostic& outDiagnostic) noexcept
{
    if (AreViewsValid(description) == false)
    {
        return Fail(outDiagnostic, WorldCellStatus::InvalidArgument, WorldCellIssue::InputView);
    }
    ManifestCounts counts =
    {
        .Strings = description.Strings.GetSize(),
        .Cells = description.Cells.GetSize(),
        .Objects = description.Objects.GetSize(),
        .Entries = description.Entries.GetSize(),
        .References = description.References.GetSize(),
        .Dependencies = description.Dependencies.GetSize(),
        .ObjectUses = description.ObjectUses.GetSize(),
        .CellUses = description.CellUses.GetSize(),
    };
    if (AreCountsAdmitted(counts) == false)
    {
        return Fail(outDiagnostic, WorldCellStatus::LimitExceeded, WorldCellIssue::Count);
    }
    for (usize i = 0; i < counts.Strings; ++i)
    {
        const usize size = description.Strings[i].size();
        // Bounding every string first keeps the running total far from overflow.
        if (size > format::MAX_STRING_BYTES || counts.StringBytes > format::MAX_MANIFEST_BYTES)
        {
            return Fail(outDiagnostic, WorldCellStatus::LimitExceeded, WorldCellIssue::StringLength, i);
        }
        counts.StringBytes += size;
    }
    if (ComputeManifestBytes(counts) > uint64{format::MAX_MANIFEST_BYTES})
    {
        return Fail(outDiagnostic, WorldCellStatus::LimitExceeded, WorldCellIssue::Size);
    }
    const ManifestLayout layout = MakeManifestLayout(counts);
    foundation::Array<uint8> bytes;
    if (bytes.TryResize(layout.End) == false)
    {
        return Fail(outDiagnostic, WorldCellStatus::OutOfMemory, WorldCellIssue::None);
    }
    EncodeHeader(bytes.GetData(), description, counts);
    EncodeTables(bytes.GetData(), layout, description);
    WorldCellManifestView view;
    WorldCellStatus status = ValidateManifestStructure(bytes.AsView(), format::MAX_MANIFEST_BYTES, view, outDiagnostic);
    if (status == WorldCellStatus::Ok)
    {
        status = WriteCellResults(view, bytes.GetData(), outDiagnostic);
    }
    if (status == WorldCellStatus::Ok)
    {
        status = WriteAlwaysLoaded(view, bytes.GetData(), outDiagnostic);
    }
    if (status != WorldCellStatus::Ok)
    {
        return status;
    }
    WriteDigest(bytes.GetData(), format::CONTENT_DIGEST_OFFSET, ComputeContentDigest(bytes.AsView()));
    outBytes = Move(bytes);
    outDiagnostic = {};
    return WorldCellStatus::Ok;
}
} // namespace ludus::content::world_cells
