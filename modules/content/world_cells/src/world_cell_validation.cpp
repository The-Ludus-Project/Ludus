#include "internal/world_cell_manifest_access.h"

#include <ludus/foundation/base/checked_integer.hpp>
#include <ludus/foundation/math/scalar.hpp>

namespace ludus::content::world_cells
{
namespace format = world_cell_format;

namespace
{
using UseReader = WorldCellDependencyUse (*)(const WorldCellManifestView& view, usize index) noexcept;

bool AreBoundsFinite(const WorldCellBounds& bounds) noexcept
{
    return math::IsFinite(bounds.MinimumX) == true && math::IsFinite(bounds.MinimumZ) == true &&
           math::IsFinite(bounds.MaximumX) == true && math::IsFinite(bounds.MaximumZ) == true;
}

/// Finds an object among a cell's entries, which are ordered by object index.
bool HasCellEntry(const WorldCellManifestView& view, const WorldCell& cell, uint32 object) noexcept
{
    usize low = cell.FirstEntry;
    usize high = low + cell.EntryCount;
    while (low < high)
    {
        const usize middle = low + (high - low) / 2;
        const uint32 candidate = GetEntry(view, middle).Object;
        if (candidate == object)
        {
            return true;
        }
        if (candidate < object)
        {
            low = middle + 1;
        }
        else
        {
            high = middle;
        }
    }
    return false;
}

/// Whether a cell lists a dependency at least as strongly as `use` needs it.
bool HasCellUse(const WorldCellManifestView& view, const WorldCell& cell, const WorldCellDependencyUse& use) noexcept
{
    usize low = cell.FirstUse;
    usize high = low + cell.UseCount;
    while (low < high)
    {
        const usize middle = low + (high - low) / 2;
        const WorldCellDependencyUse candidate = GetCellUse(view, middle);
        if (candidate.Dependency == use.Dependency)
        {
            return use.Level == WorldCellDependencyLevel::Optional ||
                   candidate.Level == WorldCellDependencyLevel::Required;
        }
        if (candidate.Dependency < use.Dependency)
        {
            low = middle + 1;
        }
        else
        {
            high = middle;
        }
    }
    return false;
}

WorldCellStatus ValidateHeader(foundation::BorrowedView<const uint8> bytes,
                               usize maximumBytes,
                               ManifestCounts& outCounts,
                               WorldCellDiagnostic& outDiagnostic) noexcept
{
    if (bytes.IsValid() == false || maximumBytes > format::MAX_MANIFEST_BYTES)
    {
        return Fail(outDiagnostic, WorldCellStatus::InvalidArgument, WorldCellIssue::InputView);
    }
    const usize size = bytes.GetSize();
    if (size > maximumBytes)
    {
        return Fail(outDiagnostic, WorldCellStatus::LimitExceeded, WorldCellIssue::Size);
    }
    if (size < format::HEADER_BYTES)
    {
        return Fail(outDiagnostic, WorldCellStatus::Malformed, WorldCellIssue::Size);
    }
    const uint8* data = bytes.GetDataOrNull();
    for (usize i = 0; i < format::MAGIC.size(); ++i)
    {
        if (data[format::MAGIC_OFFSET + i] != static_cast<uint8>(format::MAGIC[i]))
        {
            return Fail(outDiagnostic, WorldCellStatus::Malformed, WorldCellIssue::Magic);
        }
    }
    if (ReadField<uint32>(data, format::FORMAT_VERSION_OFFSET) != format::FORMAT_VERSION_1)
    {
        return Fail(outDiagnostic, WorldCellStatus::UnsupportedVersion, WorldCellIssue::FormatVersion);
    }
    const ManifestCounts counts = WorldCellManifestAccess::ReadCounts(data);
    if (AreCountsAdmitted(counts) == false)
    {
        return Fail(outDiagnostic, WorldCellStatus::LimitExceeded, WorldCellIssue::Count);
    }
    if (ComputeManifestBytes(counts) != uint64{size})
    {
        return Fail(outDiagnostic, WorldCellStatus::Malformed, WorldCellIssue::Size);
    }
    outCounts = counts;
    return WorldCellStatus::Ok;
}

WorldCellStatus ValidateStrings(const WorldCellManifestView& view, WorldCellDiagnostic& outDiagnostic) noexcept
{
    const ManifestCounts counts = WorldCellManifestAccess::GetCounts(view);
    const uint8* records = WorldCellManifestAccess::GetStringRecords(view);
    usize begin = 0;
    std::string_view previous;
    for (usize i = 0; i < counts.Strings; ++i)
    {
        const usize end = ReadField<uint32>(records, i * format::STRING_RECORD_BYTES);
        if (end <= begin || end > counts.StringBytes || end - begin > format::MAX_STRING_BYTES)
        {
            return Fail(outDiagnostic, WorldCellStatus::Malformed, WorldCellIssue::StringLength, i);
        }
        const std::string_view value = view.GetString(i);
        if (i > 0 && (previous < value) == false)
        {
            return Fail(outDiagnostic, WorldCellStatus::Malformed, WorldCellIssue::StringOrder, i);
        }
        previous = value;
        begin = end;
    }
    if (begin != counts.StringBytes)
    {
        return Fail(outDiagnostic, WorldCellStatus::Malformed, WorldCellIssue::StringLength, counts.Strings);
    }
    return WorldCellStatus::Ok;
}

WorldCellStatus ValidateHeaderFields(const WorldCellManifestView& view, WorldCellDiagnostic& outDiagnostic) noexcept
{
    const WorldCellManifestHeader header = view.GetHeader();
    if (header.GeneratorVersion == 0)
    {
        return Fail(outDiagnostic, WorldCellStatus::Malformed, WorldCellIssue::GeneratorVersion);
    }
    if (header.Partition.Kind == 0 || header.Partition.Version == 0)
    {
        return Fail(outDiagnostic, WorldCellStatus::Malformed, WorldCellIssue::Partition);
    }
    for (usize i = 0; i < format::PARTITION_PARAMETER_COUNT; ++i)
    {
        if (math::IsFinite(header.Partition.Parameters[i]) == false)
        {
            return Fail(outDiagnostic, WorldCellStatus::Malformed, WorldCellIssue::Partition);
        }
    }
    if (header.WorldId >= view.GetStringCount())
    {
        return Fail(outDiagnostic, WorldCellStatus::Malformed, WorldCellIssue::WorldId);
    }
    return WorldCellStatus::Ok;
}

WorldCellStatus ValidateDependencies(const WorldCellManifestView& view, WorldCellDiagnostic& outDiagnostic) noexcept
{
    uint32 previousId = 0;
    for (usize i = 0; i < view.GetDependencyCount(); ++i)
    {
        const WorldCellDependency dependency = GetDependency(view, i);
        if (dependency.Id >= view.GetStringCount() || (i > 0 && dependency.Id <= previousId))
        {
            return Fail(outDiagnostic, WorldCellStatus::Malformed, WorldCellIssue::DependencyOrder, i);
        }
        if (dependency.Kind >= view.GetStringCount())
        {
            return Fail(outDiagnostic, WorldCellStatus::Malformed, WorldCellIssue::DependencyKind, i);
        }
        previousId = dependency.Id;
    }
    return WorldCellStatus::Ok;
}

/// Checks one run of uses. @pre The run lies inside its table.
WorldCellStatus ValidateUseRun(const WorldCellManifestView& view,
                               UseReader readUse,
                               usize first,
                               usize count,
                               WorldCellIssue dependencyIssue,
                               WorldCellIssue levelIssue,
                               WorldCellDiagnostic& outDiagnostic) noexcept
{
    uint32 previous = 0;
    for (usize i = first; i < first + count; ++i)
    {
        const WorldCellDependencyUse use = readUse(view, i);
        if (use.Dependency >= view.GetDependencyCount() || (i > first && use.Dependency <= previous))
        {
            return Fail(outDiagnostic, WorldCellStatus::Malformed, dependencyIssue, i);
        }
        if (static_cast<uint32>(use.Level) >= format::LEVEL_COUNT)
        {
            return Fail(outDiagnostic, WorldCellStatus::Malformed, levelIssue, i);
        }
        previous = use.Dependency;
    }
    return WorldCellStatus::Ok;
}

/// @pre Every object ID names a string and the object's reference run lies inside the table.
WorldCellStatus ValidateReferences(const WorldCellManifestView& view,
                                   const WorldCellObject& object,
                                   WorldCellDiagnostic& outDiagnostic) noexcept
{
    WorldCellReference previous;
    for (usize i = object.FirstReference; i < usize{object.FirstReference} + object.ReferenceCount; ++i)
    {
        const WorldCellReference reference = GetReference(view, i);
        if (static_cast<uint32>(reference.Kind) >= format::REFERENCE_KIND_COUNT)
        {
            return Fail(outDiagnostic, WorldCellStatus::Malformed, WorldCellIssue::ReferenceKind, i);
        }
        if (reference.Relation >= view.GetStringCount() || reference.Target >= view.GetStringCount())
        {
            return Fail(outDiagnostic, WorldCellStatus::Malformed, WorldCellIssue::ReferenceTarget, i);
        }
        const bool isExternal = reference.Kind == WorldCellReferenceKind::External;
        const bool hasObject = reference.Object != format::NO_INDEX;
        if (isExternal == hasObject ||
            (hasObject == true &&
             (reference.Object >= view.GetObjectCount() || GetObject(view, reference.Object).Id != reference.Target)))
        {
            return Fail(outDiagnostic, WorldCellStatus::Malformed, WorldCellIssue::ReferenceTarget, i);
        }
        if (i > object.FirstReference)
        {
            const bool isOrdered = previous.Relation != reference.Relation ? previous.Relation < reference.Relation
                                   : previous.Target != reference.Target   ? previous.Target < reference.Target
                                                                           : previous.Kind < reference.Kind;
            if (isOrdered == false)
            {
                return Fail(outDiagnostic, WorldCellStatus::Malformed, WorldCellIssue::ReferenceOrder, i);
            }
        }
        if (reference.Kind == WorldCellReferenceKind::Required && IsCellObject(object) == false &&
            IsCellObject(GetObject(view, reference.Object)) == true)
        {
            return Fail(outDiagnostic, WorldCellStatus::Malformed, WorldCellIssue::ReferenceResidency, i);
        }
        previous = reference;
    }
    return WorldCellStatus::Ok;
}

WorldCellIssue FindObjectIssue(const WorldCellManifestView& view, usize index, const WorldCellObject& object) noexcept
{
    if (static_cast<uint32>(object.Residency) >= format::RESIDENCY_COUNT)
    {
        return WorldCellIssue::ObjectResidency;
    }
    const bool isCellObject = IsCellObject(object);
    if ((isCellObject == true && object.OwnerCell >= view.GetCellCount()) ||
        (isCellObject == false && object.OwnerCell != format::NO_INDEX))
    {
        return WorldCellIssue::ObjectOwner;
    }
    if (object.Anchor >= view.GetObjectCount() || (isCellObject == false && object.Anchor != index))
    {
        return WorldCellIssue::ObjectAnchor;
    }
    const WorldCellObject anchor = GetObject(view, object.Anchor);
    if (anchor.Anchor != object.Anchor || anchor.OwnerCell != object.OwnerCell)
    {
        return WorldCellIssue::ObjectAnchor;
    }
    if (math::IsFinite(object.Pivot) == false || math::IsFinite(object.Minimum) == false ||
        math::IsFinite(object.Maximum) == false || object.Minimum.X > object.Maximum.X ||
        object.Minimum.Y > object.Maximum.Y || object.Minimum.Z > object.Maximum.Z)
    {
        return WorldCellIssue::ObjectBounds;
    }
    return WorldCellIssue::None;
}

WorldCellStatus ValidateObjects(const WorldCellManifestView& view, WorldCellDiagnostic& outDiagnostic) noexcept
{
    usize nextReference = 0;
    usize nextUse = 0;
    uint32 previousId = 0;
    // IDs and runs first, so that references may look up any object.
    for (usize i = 0; i < view.GetObjectCount(); ++i)
    {
        const WorldCellObject object = GetObject(view, i);
        if (object.Id >= view.GetStringCount() || (i > 0 && object.Id <= previousId))
        {
            return Fail(outDiagnostic, WorldCellStatus::Malformed, WorldCellIssue::ObjectOrder, i);
        }
        if (object.FirstReference != nextReference || object.ReferenceCount > view.GetReferenceCount() - nextReference)
        {
            return Fail(outDiagnostic, WorldCellStatus::Malformed, WorldCellIssue::ObjectReferences, i);
        }
        if (object.FirstUse != nextUse || object.UseCount > view.GetObjectUseCount() - nextUse)
        {
            return Fail(outDiagnostic, WorldCellStatus::Malformed, WorldCellIssue::ObjectUses, i);
        }
        nextReference += object.ReferenceCount;
        nextUse += object.UseCount;
        previousId = object.Id;
    }
    if (nextReference != view.GetReferenceCount())
    {
        return Fail(outDiagnostic, WorldCellStatus::Malformed, WorldCellIssue::ObjectReferences, view.GetObjectCount());
    }
    if (nextUse != view.GetObjectUseCount())
    {
        return Fail(outDiagnostic, WorldCellStatus::Malformed, WorldCellIssue::ObjectUses, view.GetObjectCount());
    }
    for (usize i = 0; i < view.GetObjectCount(); ++i)
    {
        const WorldCellObject object = GetObject(view, i);
        const WorldCellIssue issue = FindObjectIssue(view, i, object);
        if (issue != WorldCellIssue::None)
        {
            return Fail(outDiagnostic, WorldCellStatus::Malformed, issue, i);
        }
        WorldCellStatus status = ValidateReferences(view, object, outDiagnostic);
        if (status != WorldCellStatus::Ok)
        {
            return status;
        }
        status = ValidateUseRun(view,
                                GetObjectUse,
                                object.FirstUse,
                                object.UseCount,
                                WorldCellIssue::ObjectUseDependency,
                                WorldCellIssue::ObjectUseLevel,
                                outDiagnostic);
        if (status != WorldCellStatus::Ok)
        {
            return status;
        }
    }
    return WorldCellStatus::Ok;
}

/// Checks that a cell holds what one of its objects needs. @pre The entry names a valid cell object.
WorldCellStatus ValidateActivation(const WorldCellManifestView& view,
                                   usize cellIndex,
                                   const WorldCell& cell,
                                   usize entryIndex,
                                   const WorldCellObject& object,
                                   WorldCellDiagnostic& outDiagnostic) noexcept
{
    for (usize i = 0; i < object.ReferenceCount; ++i)
    {
        const WorldCellReference reference = GetReference(view, object.FirstReference + i);
        if (reference.Kind == WorldCellReferenceKind::Required &&
            IsCellObject(GetObject(view, reference.Object)) == true &&
            HasCellEntry(view, cell, reference.Object) == false)
        {
            return Fail(outDiagnostic, WorldCellStatus::Malformed, WorldCellIssue::EntryClosure, entryIndex);
        }
    }
    for (usize i = 0; i < object.UseCount; ++i)
    {
        if (HasCellUse(view, cell, GetObjectUse(view, object.FirstUse + i)) == false)
        {
            return Fail(outDiagnostic, WorldCellStatus::Malformed, WorldCellIssue::CellDependencies, cellIndex);
        }
    }
    return WorldCellStatus::Ok;
}

WorldCellStatus ValidateEntries(const WorldCellManifestView& view,
                                usize cellIndex,
                                const WorldCell& cell,
                                usize& inoutOwnedEntries,
                                WorldCellDiagnostic& outDiagnostic) noexcept
{
    uint32 previous = 0;
    const usize last = usize{cell.FirstEntry} + cell.EntryCount;
    // Order first: the activation check searches the run.
    for (usize i = cell.FirstEntry; i < last; ++i)
    {
        const WorldCellEntry entry = GetEntry(view, i);
        if (i > cell.FirstEntry && entry.Object <= previous)
        {
            return Fail(outDiagnostic, WorldCellStatus::Malformed, WorldCellIssue::EntryOrder, i);
        }
        if (entry.Object >= view.GetObjectCount() || IsCellObject(GetObject(view, entry.Object)) == false)
        {
            return Fail(outDiagnostic, WorldCellStatus::Malformed, WorldCellIssue::EntryObject, i);
        }
        if (entry.Flags == 0 || (entry.Flags & ~format::ENTRY_FLAGS) != 0)
        {
            return Fail(outDiagnostic, WorldCellStatus::Malformed, WorldCellIssue::EntryFlags, i);
        }
        previous = entry.Object;
    }
    for (usize i = cell.FirstEntry; i < last; ++i)
    {
        const WorldCellEntry entry = GetEntry(view, i);
        const WorldCellObject object = GetObject(view, entry.Object);
        const bool isOwned = (entry.Flags & format::ENTRY_OWNED) != 0;
        if (isOwned != (object.OwnerCell == cellIndex))
        {
            return Fail(outDiagnostic, WorldCellStatus::Malformed, WorldCellIssue::EntryOwner, i);
        }
        inoutOwnedEntries += isOwned == true ? 1 : 0;
        const WorldCellStatus status = ValidateActivation(view, cellIndex, cell, i, object, outDiagnostic);
        if (status != WorldCellStatus::Ok)
        {
            return status;
        }
    }
    return WorldCellStatus::Ok;
}

WorldCellStatus ValidateCells(const WorldCellManifestView& view, WorldCellDiagnostic& outDiagnostic) noexcept
{
    usize nextEntry = 0;
    usize nextUse = 0;
    usize ownedEntries = 0;
    WorldCellAddress previous;
    for (usize i = 0; i < view.GetCellCount(); ++i)
    {
        const WorldCell cell = GetCell(view, i);
        if (i > 0 && IsAddressBefore(previous, cell.Address) == false)
        {
            return Fail(outDiagnostic, WorldCellStatus::Malformed, WorldCellIssue::CellOrder, i);
        }
        if (AreBoundsFinite(cell.Bounds) == false || cell.Bounds.MinimumX >= cell.Bounds.MaximumX ||
            cell.Bounds.MinimumZ >= cell.Bounds.MaximumZ)
        {
            return Fail(outDiagnostic, WorldCellStatus::Malformed, WorldCellIssue::CellBounds, i);
        }
        if (cell.FirstEntry != nextEntry || cell.EntryCount == 0 || cell.EntryCount > view.GetEntryCount() - nextEntry)
        {
            return Fail(outDiagnostic, WorldCellStatus::Malformed, WorldCellIssue::CellEntries, i);
        }
        if (cell.FirstUse != nextUse || cell.UseCount > view.GetCellUseCount() - nextUse)
        {
            return Fail(outDiagnostic, WorldCellStatus::Malformed, WorldCellIssue::CellUses, i);
        }
        WorldCellStatus status = ValidateUseRun(view,
                                                GetCellUse,
                                                cell.FirstUse,
                                                cell.UseCount,
                                                WorldCellIssue::CellUseDependency,
                                                WorldCellIssue::CellUseLevel,
                                                outDiagnostic);
        if (status != WorldCellStatus::Ok)
        {
            return status;
        }
        status = ValidateEntries(view, i, cell, ownedEntries, outDiagnostic);
        if (status != WorldCellStatus::Ok)
        {
            return status;
        }
        nextEntry += cell.EntryCount;
        nextUse += cell.UseCount;
        previous = cell.Address;
    }
    if (nextEntry != view.GetEntryCount())
    {
        return Fail(outDiagnostic, WorldCellStatus::Malformed, WorldCellIssue::CellEntries, view.GetCellCount());
    }
    if (nextUse != view.GetCellUseCount())
    {
        return Fail(outDiagnostic, WorldCellStatus::Malformed, WorldCellIssue::CellUses, view.GetCellCount());
    }
    // An Owned entry matches its object's owner cell and entries are unique in a cell, so an object
    // has at most one. Equal counts therefore give every cell object exactly one.
    usize cellObjects = 0;
    for (usize i = 0; i < view.GetObjectCount(); ++i)
    {
        cellObjects += IsCellObject(GetObject(view, i)) == true ? 1 : 0;
    }
    if (ownedEntries != cellObjects)
    {
        return Fail(outDiagnostic, WorldCellStatus::Malformed, WorldCellIssue::ObjectOwner);
    }
    return WorldCellStatus::Ok;
}
} // namespace

const uint8* WorldCellManifestAccess::GetStringRecords(const WorldCellManifestView& view) noexcept
{
    return view.mBytesOrNull + GetLayout(view).Strings;
}

WorldCellStatus ValidateManifestStructure(foundation::BorrowedView<const uint8> bytes,
                                          usize maximumBytes,
                                          WorldCellManifestView& outView,
                                          WorldCellDiagnostic& outDiagnostic) noexcept
{
    ManifestCounts counts;
    WorldCellStatus status = ValidateHeader(bytes, maximumBytes, counts, outDiagnostic);
    if (status != WorldCellStatus::Ok)
    {
        return status;
    }
    const WorldCellManifestView view = WorldCellManifestAccess::MakeView(bytes.GetDataOrNull(), counts);
    using Validator = WorldCellStatus (*)(const WorldCellManifestView&, WorldCellDiagnostic&) noexcept;
    // Later passes rely on the ranges and orders that earlier ones establish.
    constexpr Validator VALIDATORS[] = {
        ValidateStrings,
        ValidateHeaderFields,
        ValidateDependencies,
        ValidateObjects,
        ValidateCells,
    };
    for (const Validator validator : VALIDATORS)
    {
        status = validator(view, outDiagnostic);
        if (status != WorldCellStatus::Ok)
        {
            return status;
        }
    }
    outView = view;
    return WorldCellStatus::Ok;
}

bool TryComputeCellBytes(const WorldCellManifestView& view,
                         const WorldCell& cell,
                         uint64& outRequiredBytes,
                         uint64& outOptionalBytes) noexcept
{
    uint64 requiredBytes = 0;
    uint64 optionalBytes = 0;
    for (usize i = 0; i < cell.UseCount; ++i)
    {
        const WorldCellDependencyUse use = GetCellUse(view, cell.FirstUse + i);
        uint64& total = use.Level == WorldCellDependencyLevel::Required ? requiredBytes : optionalBytes;
        if (foundation::TryAdd(total, GetDependency(view, use.Dependency).Bytes, total) == false)
        {
            return false;
        }
    }
    outRequiredBytes = requiredBytes;
    outOptionalBytes = optionalBytes;
    return true;
}

Digest ComputeContentDigest(foundation::BorrowedView<const uint8> bytes) noexcept
{
    LUDUS_ASSERT(bytes.GetSize() >= format::HEADER_BYTES);
    const uint8* data = bytes.GetDataOrNull();
    Hasher hasher;
    // A manifest is far below SHA-256's length limit, the only failure of Add.
    [[maybe_unused]] const bool isAdded =
        hasher.Add({data, format::CONTENT_DIGEST_OFFSET}) == true &&
        hasher.Add({data + format::HEADER_BYTES, bytes.GetSize() - format::HEADER_BYTES}) == true;
    LUDUS_ASSERT(isAdded == true);
    return hasher.Finish();
}

WorldCellStatus ReadWorldCellManifest(foundation::BorrowedView<const uint8> bytes,
                                      usize maximumBytes,
                                      WorldCellManifestView& outView,
                                      WorldCellDiagnostic& outDiagnostic) noexcept
{
    WorldCellManifestView view;
    const WorldCellStatus status = ValidateManifestStructure(bytes, maximumBytes, view, outDiagnostic);
    if (status != WorldCellStatus::Ok)
    {
        return status;
    }
    for (usize i = 0; i < view.GetCellCount(); ++i)
    {
        const WorldCell cell = GetCell(view, i);
        uint64 requiredBytes = 0;
        uint64 optionalBytes = 0;
        if (TryComputeCellBytes(view, cell, requiredBytes, optionalBytes) == false ||
            requiredBytes != cell.RequiredBytes || optionalBytes != cell.OptionalBytes)
        {
            return Fail(outDiagnostic, WorldCellStatus::Malformed, WorldCellIssue::CellBytes, i);
        }
    }
    if (ComputeContentDigest(bytes) != view.GetHeader().ContentDigest)
    {
        return Fail(outDiagnostic, WorldCellStatus::Malformed, WorldCellIssue::ContentDigest);
    }
    outView = view;
    outDiagnostic = {};
    return WorldCellStatus::Ok;
}
} // namespace ludus::content::world_cells
