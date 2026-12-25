#include "internal/world_cell_manifest_access.h"

#include <bit>

namespace ludus::content::world_cells
{
namespace format = world_cell_format;

namespace
{
float64 ReadFloat64(const uint8* bytes, usize offset) noexcept
{
    return std::bit_cast<float64>(ReadField<uint64>(bytes, offset));
}

// Signed fields are two's complement; the conversion is exact since C++20.
int32 ReadInt32(const uint8* bytes, usize offset) noexcept
{
    return static_cast<int32>(ReadField<uint32>(bytes, offset));
}

math::Vector3d ReadPosition(const uint8* bytes, usize offset) noexcept
{
    return math::Vector3d{ReadFloat64(bytes, offset),
                          ReadFloat64(bytes, offset + sizeof(float64)),
                          ReadFloat64(bytes, offset + 2 * sizeof(float64))};
}

WorldCellDependencyUse DecodeUse(const uint8* record) noexcept
{
    WorldCellDependencyUse use;
    use.Dependency = ReadField<uint32>(record, format::USE_DEPENDENCY_FIELD);
    use.Level = static_cast<WorldCellDependencyLevel>(ReadField<uint32>(record, format::USE_LEVEL_FIELD));
    return use;
}
} // namespace

Digest ReadDigest(const uint8* bytes, usize offset) noexcept
{
    Digest digest;
    for (usize i = 0; i < format::DIGEST_BYTES; ++i)
    {
        digest.Data[i] = bytes[offset + i];
    }
    return digest;
}

void WriteDigest(uint8* bytes, usize offset, const Digest& digest) noexcept
{
    for (usize i = 0; i < format::DIGEST_BYTES; ++i)
    {
        bytes[offset + i] = digest.Data[i];
    }
}

void WriteFloat64(uint8* bytes, usize offset, float64 value) noexcept
{
    WriteField<uint64>(bytes, offset, std::bit_cast<uint64>(value));
}

bool AreCountsAdmitted(const ManifestCounts& counts) noexcept
{
    return counts.Strings <= format::MAX_STRINGS && counts.Cells <= format::MAX_CELLS &&
           counts.Objects <= format::MAX_OBJECTS && counts.Entries <= format::MAX_ENTRIES &&
           counts.References <= format::MAX_REFERENCES && counts.Dependencies <= format::MAX_DEPENDENCIES &&
           counts.ObjectUses <= format::MAX_DEPENDENCY_USES && counts.CellUses <= format::MAX_DEPENDENCY_USES &&
           counts.StringBytes <= format::MAX_MANIFEST_BYTES;
}

uint64 ComputeManifestBytes(const ManifestCounts& counts) noexcept
{
    return uint64{format::HEADER_BYTES} + uint64{counts.Strings} * format::STRING_RECORD_BYTES +
           uint64{counts.Cells} * format::CELL_RECORD_BYTES + uint64{counts.Objects} * format::OBJECT_RECORD_BYTES +
           uint64{counts.Entries} * format::ENTRY_RECORD_BYTES +
           uint64{counts.References} * format::REFERENCE_RECORD_BYTES +
           uint64{counts.Dependencies} * format::DEPENDENCY_RECORD_BYTES +
           (uint64{counts.ObjectUses} + uint64{counts.CellUses}) * format::USE_RECORD_BYTES +
           uint64{counts.StringBytes};
}

ManifestLayout MakeManifestLayout(const ManifestCounts& counts) noexcept
{
    ManifestLayout layout;
    layout.Strings = format::HEADER_BYTES;
    layout.Cells = layout.Strings + counts.Strings * format::STRING_RECORD_BYTES;
    layout.Objects = layout.Cells + counts.Cells * format::CELL_RECORD_BYTES;
    layout.Entries = layout.Objects + counts.Objects * format::OBJECT_RECORD_BYTES;
    layout.References = layout.Entries + counts.Entries * format::ENTRY_RECORD_BYTES;
    layout.Dependencies = layout.References + counts.References * format::REFERENCE_RECORD_BYTES;
    layout.ObjectUses = layout.Dependencies + counts.Dependencies * format::DEPENDENCY_RECORD_BYTES;
    layout.CellUses = layout.ObjectUses + counts.ObjectUses * format::USE_RECORD_BYTES;
    layout.StringData = layout.CellUses + counts.CellUses * format::USE_RECORD_BYTES;
    layout.End = layout.StringData + counts.StringBytes;
    return layout;
}

ManifestCounts WorldCellManifestAccess::ReadCounts(const uint8* bytes) noexcept
{
    return
    {
        .Strings = ReadField<uint32>(bytes, format::STRING_COUNT_OFFSET),
        .Cells = ReadField<uint32>(bytes, format::CELL_COUNT_OFFSET),
        .Objects = ReadField<uint32>(bytes, format::OBJECT_COUNT_OFFSET),
        .Entries = ReadField<uint32>(bytes, format::ENTRY_COUNT_OFFSET),
        .References = ReadField<uint32>(bytes, format::REFERENCE_COUNT_OFFSET),
        .Dependencies = ReadField<uint32>(bytes, format::DEPENDENCY_COUNT_OFFSET),
        .ObjectUses = ReadField<uint32>(bytes, format::OBJECT_USE_COUNT_OFFSET),
        .CellUses = ReadField<uint32>(bytes, format::CELL_USE_COUNT_OFFSET),
        .StringBytes = ReadField<uint32>(bytes, format::STRING_BYTES_OFFSET),
    };
}

WorldCellManifestView WorldCellManifestAccess::MakeView(const uint8* bytes, const ManifestCounts& counts) noexcept
{
    // Admitted counts are at most the format limits, so they fit uint32.
    WorldCellManifestView view;
    view.mBytesOrNull = bytes;
    view.mStringCount = static_cast<uint32>(counts.Strings);
    view.mCellCount = static_cast<uint32>(counts.Cells);
    view.mObjectCount = static_cast<uint32>(counts.Objects);
    view.mEntryCount = static_cast<uint32>(counts.Entries);
    view.mReferenceCount = static_cast<uint32>(counts.References);
    view.mDependencyCount = static_cast<uint32>(counts.Dependencies);
    view.mObjectUseCount = static_cast<uint32>(counts.ObjectUses);
    view.mCellUseCount = static_cast<uint32>(counts.CellUses);
    view.mStringBytes = static_cast<uint32>(counts.StringBytes);
    return view;
}

ManifestCounts WorldCellManifestAccess::GetCounts(const WorldCellManifestView& view) noexcept
{
    return
    {
        .Strings = view.mStringCount,
        .Cells = view.mCellCount,
        .Objects = view.mObjectCount,
        .Entries = view.mEntryCount,
        .References = view.mReferenceCount,
        .Dependencies = view.mDependencyCount,
        .ObjectUses = view.mObjectUseCount,
        .CellUses = view.mCellUseCount,
        .StringBytes = view.mStringBytes,
    };
}

ManifestLayout WorldCellManifestAccess::GetLayout(const WorldCellManifestView& view) noexcept
{
    return MakeManifestLayout(GetCounts(view));
}

WorldCellManifestHeader WorldCellManifestView::GetHeader() const noexcept
{
    WorldCellManifestHeader header;
    if (mBytesOrNull == nullptr)
    {
        return header;
    }
    header.GeneratorVersion = ReadField<uint32>(mBytesOrNull, format::GENERATOR_VERSION_OFFSET);
    header.Partition.Kind = ReadField<uint32>(mBytesOrNull, format::PARTITION_KIND_OFFSET);
    header.Partition.Version = ReadField<uint32>(mBytesOrNull, format::PARTITION_VERSION_OFFSET);
    for (usize i = 0; i < format::PARTITION_PARAMETER_COUNT; ++i)
    {
        header.Partition.Parameters[i] =
            ReadFloat64(mBytesOrNull, format::PARTITION_PARAMETERS_OFFSET + i * sizeof(float64));
    }
    header.WorldId = ReadField<uint32>(mBytesOrNull, format::WORLD_ID_OFFSET);
    header.AlwaysLoadedRequiredBytes = ReadField<uint64>(mBytesOrNull, format::ALWAYS_LOADED_REQUIRED_BYTES_OFFSET);
    header.AlwaysLoadedOptionalBytes = ReadField<uint64>(mBytesOrNull, format::ALWAYS_LOADED_OPTIONAL_BYTES_OFFSET);
    header.AlwaysLoadedIdentity = ReadDigest(mBytesOrNull, format::ALWAYS_LOADED_IDENTITY_OFFSET);
    header.SourceDigest = ReadDigest(mBytesOrNull, format::SOURCE_DIGEST_OFFSET);
    header.ContentDigest = ReadDigest(mBytesOrNull, format::CONTENT_DIGEST_OFFSET);
    return header;
}

std::string_view WorldCellManifestView::GetString(usize index) const noexcept
{
    if (mBytesOrNull == nullptr || index >= mStringCount)
    {
        return {};
    }
    const ManifestLayout layout = WorldCellManifestAccess::GetLayout(*this);
    const uint8* records = mBytesOrNull + layout.Strings;
    const usize begin = index == 0 ? 0 : ReadField<uint32>(records, (index - 1) * format::STRING_RECORD_BYTES);
    const usize end = ReadField<uint32>(records, index * format::STRING_RECORD_BYTES);
    return std::string_view(reinterpret_cast<const char*>(mBytesOrNull + layout.StringData + begin), end - begin);
}

WorldCell GetCell(const WorldCellManifestView& view, usize index) noexcept
{
    WorldCell cell;
    [[maybe_unused]] const WorldCellStatus status = view.TryGetCell(index, cell);
    LUDUS_ASSERT(status == WorldCellStatus::Ok);
    return cell;
}

WorldCellObject GetObject(const WorldCellManifestView& view, usize index) noexcept
{
    WorldCellObject object;
    [[maybe_unused]] const WorldCellStatus status = view.TryGetObject(index, object);
    LUDUS_ASSERT(status == WorldCellStatus::Ok);
    return object;
}

WorldCellEntry GetEntry(const WorldCellManifestView& view, usize index) noexcept
{
    WorldCellEntry entry;
    [[maybe_unused]] const WorldCellStatus status = view.TryGetEntry(index, entry);
    LUDUS_ASSERT(status == WorldCellStatus::Ok);
    return entry;
}

WorldCellReference GetReference(const WorldCellManifestView& view, usize index) noexcept
{
    WorldCellReference reference;
    [[maybe_unused]] const WorldCellStatus status = view.TryGetReference(index, reference);
    LUDUS_ASSERT(status == WorldCellStatus::Ok);
    return reference;
}

WorldCellDependency GetDependency(const WorldCellManifestView& view, usize index) noexcept
{
    WorldCellDependency dependency;
    [[maybe_unused]] const WorldCellStatus status = view.TryGetDependency(index, dependency);
    LUDUS_ASSERT(status == WorldCellStatus::Ok);
    return dependency;
}

WorldCellDependencyUse GetObjectUse(const WorldCellManifestView& view, usize index) noexcept
{
    WorldCellDependencyUse use;
    [[maybe_unused]] const WorldCellStatus status = view.TryGetObjectUse(index, use);
    LUDUS_ASSERT(status == WorldCellStatus::Ok);
    return use;
}

WorldCellDependencyUse GetCellUse(const WorldCellManifestView& view, usize index) noexcept
{
    WorldCellDependencyUse use;
    [[maybe_unused]] const WorldCellStatus status = view.TryGetCellUse(index, use);
    LUDUS_ASSERT(status == WorldCellStatus::Ok);
    return use;
}

WorldCellStatus WorldCellManifestView::TryGetCell(usize index, WorldCell& outCell) const noexcept
{
    if (mBytesOrNull == nullptr || index >= mCellCount)
    {
        return WorldCellStatus::InvalidHandle;
    }
    const uint8* record =
        mBytesOrNull + WorldCellManifestAccess::GetLayout(*this).Cells + index * format::CELL_RECORD_BYTES;
    WorldCell cell;
    cell.Address.X = ReadInt32(record, format::CELL_X_FIELD);
    cell.Address.Z = ReadInt32(record, format::CELL_Z_FIELD);
    cell.Bounds.MinimumX = ReadFloat64(record, format::CELL_MINIMUM_X_FIELD);
    cell.Bounds.MinimumZ = ReadFloat64(record, format::CELL_MINIMUM_Z_FIELD);
    cell.Bounds.MaximumX = ReadFloat64(record, format::CELL_MAXIMUM_X_FIELD);
    cell.Bounds.MaximumZ = ReadFloat64(record, format::CELL_MAXIMUM_Z_FIELD);
    cell.FirstEntry = ReadField<uint32>(record, format::CELL_FIRST_ENTRY_FIELD);
    cell.EntryCount = ReadField<uint32>(record, format::CELL_ENTRY_COUNT_FIELD);
    cell.FirstUse = ReadField<uint32>(record, format::CELL_FIRST_USE_FIELD);
    cell.UseCount = ReadField<uint32>(record, format::CELL_USE_COUNT_FIELD);
    cell.RequiredBytes = ReadField<uint64>(record, format::CELL_REQUIRED_BYTES_FIELD);
    cell.OptionalBytes = ReadField<uint64>(record, format::CELL_OPTIONAL_BYTES_FIELD);
    cell.Identity = ReadDigest(record, format::CELL_IDENTITY_FIELD);
    outCell = cell;
    return WorldCellStatus::Ok;
}

WorldCellStatus WorldCellManifestView::TryGetObject(usize index, WorldCellObject& outObject) const noexcept
{
    if (mBytesOrNull == nullptr || index >= mObjectCount)
    {
        return WorldCellStatus::InvalidHandle;
    }
    const uint8* record =
        mBytesOrNull + WorldCellManifestAccess::GetLayout(*this).Objects + index * format::OBJECT_RECORD_BYTES;
    WorldCellObject object;
    object.Id = ReadField<uint32>(record, format::OBJECT_ID_FIELD);
    object.Residency = static_cast<WorldCellResidency>(ReadField<uint32>(record, format::OBJECT_RESIDENCY_FIELD));
    object.OwnerCell = ReadField<uint32>(record, format::OBJECT_OWNER_CELL_FIELD);
    object.Anchor = ReadField<uint32>(record, format::OBJECT_ANCHOR_FIELD);
    object.FirstReference = ReadField<uint32>(record, format::OBJECT_FIRST_REFERENCE_FIELD);
    object.ReferenceCount = ReadField<uint32>(record, format::OBJECT_REFERENCE_COUNT_FIELD);
    object.FirstUse = ReadField<uint32>(record, format::OBJECT_FIRST_USE_FIELD);
    object.UseCount = ReadField<uint32>(record, format::OBJECT_USE_COUNT_FIELD);
    object.Pivot = ReadPosition(record, format::OBJECT_PIVOT_FIELD);
    object.Minimum = ReadPosition(record, format::OBJECT_MINIMUM_FIELD);
    object.Maximum = ReadPosition(record, format::OBJECT_MAXIMUM_FIELD);
    object.SourceDigest = ReadDigest(record, format::OBJECT_SOURCE_DIGEST_FIELD);
    outObject = object;
    return WorldCellStatus::Ok;
}

WorldCellStatus WorldCellManifestView::TryGetEntry(usize index, WorldCellEntry& outEntry) const noexcept
{
    if (mBytesOrNull == nullptr || index >= mEntryCount)
    {
        return WorldCellStatus::InvalidHandle;
    }
    const uint8* record =
        mBytesOrNull + WorldCellManifestAccess::GetLayout(*this).Entries + index * format::ENTRY_RECORD_BYTES;
    outEntry.Object = ReadField<uint32>(record, format::ENTRY_OBJECT_FIELD);
    outEntry.Flags = ReadField<uint32>(record, format::ENTRY_FLAGS_FIELD);
    return WorldCellStatus::Ok;
}

WorldCellStatus WorldCellManifestView::TryGetReference(usize index, WorldCellReference& outReference) const noexcept
{
    if (mBytesOrNull == nullptr || index >= mReferenceCount)
    {
        return WorldCellStatus::InvalidHandle;
    }
    const uint8* record =
        mBytesOrNull + WorldCellManifestAccess::GetLayout(*this).References + index * format::REFERENCE_RECORD_BYTES;
    outReference.Relation = ReadField<uint32>(record, format::REFERENCE_RELATION_FIELD);
    outReference.Target = ReadField<uint32>(record, format::REFERENCE_TARGET_FIELD);
    outReference.Kind = static_cast<WorldCellReferenceKind>(ReadField<uint32>(record, format::REFERENCE_KIND_FIELD));
    outReference.Object = ReadField<uint32>(record, format::REFERENCE_OBJECT_FIELD);
    return WorldCellStatus::Ok;
}

WorldCellStatus WorldCellManifestView::TryGetDependency(usize index, WorldCellDependency& outDependency) const noexcept
{
    if (mBytesOrNull == nullptr || index >= mDependencyCount)
    {
        return WorldCellStatus::InvalidHandle;
    }
    const uint8* record =
        mBytesOrNull + WorldCellManifestAccess::GetLayout(*this).Dependencies + index * format::DEPENDENCY_RECORD_BYTES;
    outDependency.Id = ReadField<uint32>(record, format::DEPENDENCY_ID_FIELD);
    outDependency.Kind = ReadField<uint32>(record, format::DEPENDENCY_KIND_FIELD);
    outDependency.Bytes = ReadField<uint64>(record, format::DEPENDENCY_BYTES_FIELD);
    outDependency.Key = ReadDigest(record, format::DEPENDENCY_KEY_FIELD);
    return WorldCellStatus::Ok;
}

WorldCellStatus WorldCellManifestView::TryGetObjectUse(usize index, WorldCellDependencyUse& outUse) const noexcept
{
    if (mBytesOrNull == nullptr || index >= mObjectUseCount)
    {
        return WorldCellStatus::InvalidHandle;
    }
    outUse = DecodeUse(mBytesOrNull + WorldCellManifestAccess::GetLayout(*this).ObjectUses +
                       index * format::USE_RECORD_BYTES);
    return WorldCellStatus::Ok;
}

WorldCellStatus WorldCellManifestView::TryGetCellUse(usize index, WorldCellDependencyUse& outUse) const noexcept
{
    if (mBytesOrNull == nullptr || index >= mCellUseCount)
    {
        return WorldCellStatus::InvalidHandle;
    }
    outUse =
        DecodeUse(mBytesOrNull + WorldCellManifestAccess::GetLayout(*this).CellUses + index * format::USE_RECORD_BYTES);
    return WorldCellStatus::Ok;
}

WorldCellStatus WorldCellManifestView::TryFindCell(const WorldCellAddress& address, usize& outIndex) const noexcept
{
    if (mBytesOrNull == nullptr)
    {
        return WorldCellStatus::InvalidHandle;
    }
    usize low = 0;
    usize high = mCellCount;
    while (low < high)
    {
        const usize middle = low + (high - low) / 2;
        const WorldCellAddress candidate = GetCell(*this, middle).Address;
        if (candidate == address)
        {
            outIndex = middle;
            return WorldCellStatus::Ok;
        }
        if (IsAddressBefore(candidate, address) == true)
        {
            low = middle + 1;
        }
        else
        {
            high = middle;
        }
    }
    return WorldCellStatus::NotFound;
}

WorldCellStatus WorldCellManifestView::TryFindObject(std::string_view id, usize& outIndex) const noexcept
{
    if (mBytesOrNull == nullptr)
    {
        return WorldCellStatus::InvalidHandle;
    }
    usize low = 0;
    usize high = mObjectCount;
    while (low < high)
    {
        const usize middle = low + (high - low) / 2;
        const std::string_view candidate = GetString(GetObject(*this, middle).Id);
        if (candidate == id)
        {
            outIndex = middle;
            return WorldCellStatus::Ok;
        }
        if (candidate < id)
        {
            low = middle + 1;
        }
        else
        {
            high = middle;
        }
    }
    return WorldCellStatus::NotFound;
}
} // namespace ludus::content::world_cells
