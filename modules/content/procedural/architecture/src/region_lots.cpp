#include "internal/region_lots.h"

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>

namespace ludus::content::procedural::internal
{
namespace
{
using foundation::BorrowedView;
using foundation::StaticArray;

constexpr uint8 NO_LOT = 255;
/// Marks cells while the connected part of a parcel is found.
constexpr uint8 VISITED = 254;
static_assert(MAX_REGION_LOTS < VISITED);

[[nodiscard]] PlanPoint ReadPoint(GenerationByteReader& inoutReader) noexcept
{
    const uint16 x = inoutReader.ReadUInt16();
    return {x, inoutReader.ReadUInt16()};
}

void WritePoint(PlanPoint point, GenerationByteWriter& inoutWriter) noexcept
{
    inoutWriter.WriteUInt16(point.X);
    inoutWriter.WriteUInt16(point.Z);
}

[[nodiscard]] GenerationStatus Finish(const GenerationByteWriter& writer) noexcept
{
    return writer.HasFailed() == true ? GenerationStatus::OutOfMemory : GenerationStatus::Success;
}

struct Parcel final
{
    PlanPoint Key;
    RegionLotUse Use = RegionLotUse::Buildable;
    uint16 Frontage = 0;
};

/// The first rule a split breaks.
struct SplitFailure final
{
    RegionFailure Rule = RegionFailure::None;
    PlanPoint Conflict;
    uint16 Slot = 0;
    uint16 Frontage = 0;
};

/// A split in progress over the region's cells.
struct Split final
{
    uint16 Width = 0;
    uint16 Depth = 0;
    uint16 Street = 0;
    uint16 Block = 0;
    PlanPoint From;
    PlanPoint To;
    uint16 MinimumFrontage = 0;
    uint16 MaximumDepth = 0;
    foundation::Array<uint8> Cells;
    foundation::Array<uint8> Owners;
    foundation::Array<Parcel> Parcels;
    SplitFailure Failure;

    [[nodiscard]] bool HasFlag(int32 x, int32 z, uint8 flag) const noexcept
    {
        return x >= 0 && z >= 0 && x < Width && z < Depth &&
               (Cells[static_cast<usize>(z) * Width + static_cast<usize>(x)] & flag) != 0;
    }
    [[nodiscard]] uint8& GetOwner(int32 x, int32 z) noexcept
    {
        return Owners[static_cast<usize>(z) * Width + static_cast<usize>(x)];
    }
    void Reject(RegionFailure rule, PlanPoint conflict, uint16 slot, uint16 frontage) noexcept
    {
        if (Failure.Rule == RegionFailure::None)
        {
            Failure = {rule, conflict, slot, frontage};
        }
    }
    /// Edges the cell shares with the street.
    [[nodiscard]] uint16 CountFrontage(int32 x, int32 z) const noexcept
    {
        uint16 count = 0;
        count += HasFlag(x + 1, z, REGION_CELL_STREET) == true ? 1 : 0;
        count += HasFlag(x, z + 1, REGION_CELL_STREET) == true ? 1 : 0;
        count += HasFlag(x - 1, z, REGION_CELL_STREET) == true ? 1 : 0;
        count += HasFlag(x, z - 1, REGION_CELL_STREET) == true ? 1 : 0;
        return count;
    }
};

[[nodiscard]] GenerationStatus TryAddParcel(Split& inoutSplit, Parcel parcel, uint8& outIndex) noexcept
{
    if (inoutSplit.Parcels.GetSize() == MAX_REGION_LOTS)
    {
        return GenerationStatus::CapacityExceeded;
    }
    outIndex = static_cast<uint8>(inoutSplit.Parcels.GetSize());
    return inoutSplit.Parcels.TryAdd(parcel) == true ? GenerationStatus::Success : GenerationStatus::OutOfMemory;
}

// Cut each unbroken run of frontage into lots of the minimum width; the last lot absorbs the remainder. A lot is the
// block's cells straight behind its frontage. This constructs street access rather than testing for it afterwards.
[[nodiscard]] GenerationStatus CutSide(Split& inoutSplit, int32 side) noexcept
{
    const bool isAlongX = inoutSplit.From.Z == inoutSplit.To.Z;
    const int32 stepX = isAlongX == true ? 1 : 0;
    const int32 stepZ = 1 - stepX;
    const int32 inwardX = stepZ * side;
    const int32 inwardZ = stepX * side;
    const int32 length = (inoutSplit.To.X - inoutSplit.From.X) + (inoutSplit.To.Z - inoutSplit.From.Z) + 1;
    const auto isFrontage = [&](int32 position) noexcept {
        return position < length && inoutSplit.HasFlag(inoutSplit.From.X + stepX * position + inwardX,
                                                       inoutSplit.From.Z + stepZ * position + inwardZ,
                                                       REGION_CELL_BLOCK) == true;
    };
    int32 position = 0;
    while (position < length)
    {
        int32 end = position;
        while (isFrontage(end) == true)
        {
            ++end;
        }
        const int32 lots = (end - position) / inoutSplit.MinimumFrontage;
        for (int32 lot = 0; lot < lots; ++lot)
        {
            const int32 first = position + lot * inoutSplit.MinimumFrontage;
            const int32 last = lot + 1 == lots ? end : first + inoutSplit.MinimumFrontage;
            const PlanPoint key{static_cast<uint16>(inoutSplit.From.X + stepX * first + inwardX),
                                static_cast<uint16>(inoutSplit.From.Z + stepZ * first + inwardZ)};
            uint8 index = 0;
            const GenerationStatus status = TryAddParcel(inoutSplit, {key}, index);
            if (status != GenerationStatus::Success)
            {
                return status;
            }
            for (int32 column = first; column < last; ++column)
            {
                for (int32 row = 1; row <= inoutSplit.MaximumDepth; ++row)
                {
                    const int32 x = inoutSplit.From.X + stepX * column + inwardX * row;
                    const int32 z = inoutSplit.From.Z + stepZ * column + inwardZ * row;
                    if (inoutSplit.HasFlag(x, z, REGION_CELL_BLOCK) == false || inoutSplit.GetOwner(x, z) != NO_LOT)
                    {
                        break;
                    }
                    inoutSplit.GetOwner(x, z) = index;
                }
            }
        }
        position = end + 1;
    }
    return GenerationStatus::Success;
}

// Give one connected part of an owner's cells to another owner.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the old owner, then the new.
[[nodiscard]] bool TryFill(Split& inoutSplit, PlanPoint start, uint8 owner, uint8 replacement) noexcept
{
    foundation::Array<PlanPoint> pending;
    inoutSplit.GetOwner(start.X, start.Z) = replacement;
    if (pending.TryAdd(start) == false)
    {
        return false;
    }
    while (pending.IsEmpty() == false)
    {
        const PlanPoint cell = pending.GetLast();
        pending.RemoveLast();
        constexpr usize NEIGHBORS = 4;
        constexpr StaticArray<int32, NEIGHBORS> OFFSET_X{{1, 0, -1, 0}};
        constexpr StaticArray<int32, NEIGHBORS> OFFSET_Z{{0, 1, 0, -1}};
        for (usize i = 0; i < NEIGHBORS; ++i)
        {
            const int32 x = cell.X + OFFSET_X[i];
            const int32 z = cell.Z + OFFSET_Z[i];
            if (inoutSplit.HasFlag(x, z, REGION_CELL_BLOCK) == false || inoutSplit.GetOwner(x, z) != owner)
            {
                continue;
            }
            inoutSplit.GetOwner(x, z) = replacement;
            if (pending.TryAdd({static_cast<uint16>(x), static_cast<uint16>(z)}) == false)
            {
                return false;
            }
        }
    }
    return true;
}

// Whatever no lot covers becomes one parcel per connected part. It has less than the required frontage by construction.
[[nodiscard]] GenerationStatus CollectRemainders(Split& inoutSplit) noexcept
{
    for (uint16 row = 0; row < inoutSplit.Depth; ++row)
    {
        for (uint16 column = 0; column < inoutSplit.Width; ++column)
        {
            if (inoutSplit.HasFlag(column, row, REGION_CELL_BLOCK) == false ||
                inoutSplit.GetOwner(column, row) != NO_LOT)
            {
                continue;
            }
            uint8 index = 0;
            const GenerationStatus status = TryAddParcel(inoutSplit, {{column, row}, RegionLotUse::Interior}, index);
            if (status != GenerationStatus::Success)
            {
                return status;
            }
            if (TryFill(inoutSplit, {column, row}, NO_LOT, index) == false)
            {
                return GenerationStatus::OutOfMemory;
            }
        }
    }
    return GenerationStatus::Success;
}

// A lot drawn in several parts could hide land without street access behind the frontage of another part.
[[nodiscard]] GenerationStatus CheckConnected(Split& inoutSplit) noexcept
{
    for (usize i = 0; i < inoutSplit.Parcels.GetSize(); ++i)
    {
        const uint8 owner = static_cast<uint8>(i);
        if (inoutSplit.Parcels[i].Use != RegionLotUse::Buildable || inoutSplit.Parcels[i].Frontage == 0)
        {
            continue;
        }
        if (TryFill(inoutSplit, inoutSplit.Parcels[i].Key, owner, VISITED) == false)
        {
            return GenerationStatus::OutOfMemory;
        }
        for (uint16 z = 0; z < inoutSplit.Depth; ++z)
        {
            for (uint16 x = 0; x < inoutSplit.Width; ++x)
            {
                if (inoutSplit.GetOwner(x, z) == owner)
                {
                    inoutSplit.Reject(RegionFailure::Frontage, {x, z}, GetRegionSlot({x, z}), 0);
                }
                if (inoutSplit.GetOwner(x, z) == VISITED)
                {
                    inoutSplit.GetOwner(x, z) = owner;
                }
            }
        }
    }
    return GenerationStatus::Success;
}

[[nodiscard]] GenerationStatus ReadPartition(GenerationByteReader& inoutReader, usize count, Split& inoutSplit) noexcept
{
    uint16 previous = 0;
    uint8 index = 0;
    for (usize i = 0; i < count; ++i)
    {
        const uint16 lot = inoutReader.ReadUInt16();
        const PlanPoint start = ReadPoint(inoutReader);
        const uint16 width = inoutReader.ReadUInt16();
        const uint16 depth = inoutReader.ReadUInt16();
        // Rectangles of one lot are adjacent in the canonical order.
        if (lot != previous)
        {
            const GenerationStatus status = TryAddParcel(inoutSplit, {start}, index);
            if (status != GenerationStatus::Success)
            {
                return status;
            }
            previous = lot;
        }
        for (int32 z = start.Z; z < start.Z + depth; ++z)
        {
            for (int32 x = start.X; x < start.X + width; ++x)
            {
                if (inoutSplit.HasFlag(x, z, REGION_CELL_BLOCK) == false || inoutSplit.GetOwner(x, z) != NO_LOT)
                {
                    const PlanPoint cell{static_cast<uint16>(x), static_cast<uint16>(z)};
                    inoutSplit.Reject(RegionFailure::Overlap, cell, GetRegionSlot(start), 0);
                    continue;
                }
                inoutSplit.GetOwner(x, z) = index;
            }
        }
    }
    for (uint16 z = 0; z < inoutSplit.Depth; ++z)
    {
        for (uint16 x = 0; x < inoutSplit.Width; ++x)
        {
            if (inoutSplit.HasFlag(x, z, REGION_CELL_BLOCK) == true && inoutSplit.GetOwner(x, z) == NO_LOT)
            {
                inoutSplit.Reject(RegionFailure::Coverage, {x, z}, GetRegionSlot({x, z}), 0);
            }
        }
    }
    return GenerationStatus::Success;
}

// Measure every parcel from its cells, whoever drew it, and give it its persistent key.
void MeasureParcels(Split& inoutSplit) noexcept
{
    for (usize i = 0; i < inoutSplit.Parcels.GetSize(); ++i)
    {
        Parcel& parcel = inoutSplit.Parcels[i];
        parcel.Frontage = 0;
        PlanPoint first;
        PlanPoint firstFrontage;
        PlanPoint firstClosed;
        bool hasCell = false;
        bool isInterior = true;
        for (uint16 z = 0; z < inoutSplit.Depth; ++z)
        {
            for (uint16 x = 0; x < inoutSplit.Width; ++x)
            {
                if (inoutSplit.GetOwner(x, z) != i)
                {
                    continue;
                }
                const uint16 frontage = inoutSplit.CountFrontage(x, z);
                if (frontage != 0 && parcel.Frontage == 0)
                {
                    firstFrontage = {x, z};
                }
                if (hasCell == false)
                {
                    first = {x, z};
                    hasCell = true;
                }
                if (isInterior == true && inoutSplit.HasFlag(x, z, REGION_CELL_INTERIOR) == false)
                {
                    firstClosed = {x, z};
                    isInterior = false;
                }
                parcel.Frontage = static_cast<uint16>(parcel.Frontage + frontage);
            }
        }
        const bool isBuildable = parcel.Frontage >= inoutSplit.MinimumFrontage;
        parcel.Use = isBuildable == true ? RegionLotUse::Buildable : RegionLotUse::Interior;
        parcel.Key = isBuildable == true ? firstFrontage : first;
        if (isBuildable == false && isInterior == false && hasCell == true)
        {
            inoutSplit.Reject(RegionFailure::Frontage, firstClosed, GetRegionSlot(first), parcel.Frontage);
        }
    }
}

// Order parcels by slot, so an authored partition and an equal generated one give the same bytes.
void SortParcels(Split& inoutSplit) noexcept
{
    StaticArray<uint8, MAX_REGION_LOTS> order{};
    for (usize i = 0; i < inoutSplit.Parcels.GetSize(); ++i)
    {
        const uint16 slot = GetRegionSlot(inoutSplit.Parcels[i].Key);
        usize position = i;
        for (; position != 0 && GetRegionSlot(inoutSplit.Parcels[order[position - 1]].Key) > slot; --position)
        {
            order[position] = order[position - 1];
        }
        order[position] = static_cast<uint8>(i);
    }
    StaticArray<Parcel, MAX_REGION_LOTS> sorted{};
    StaticArray<uint8, MAX_REGION_LOTS> ranks{};
    for (usize i = 0; i < inoutSplit.Parcels.GetSize(); ++i)
    {
        sorted[i] = inoutSplit.Parcels[order[i]];
        ranks[order[i]] = static_cast<uint8>(i);
    }
    for (usize i = 0; i < inoutSplit.Parcels.GetSize(); ++i)
    {
        inoutSplit.Parcels[i] = sorted[i];
    }
    for (uint8& owner : inoutSplit.Owners)
    {
        owner = owner == NO_LOT ? NO_LOT : ranks[owner];
    }
}

/// A decoded split product. Owners borrows the product.
struct SplitView final
{
    uint16 Width = 0;
    uint16 Depth = 0;
    uint16 Street = 0;
    uint16 Block = 0;
    SplitFailure Failure;
    usize Count = 0;
    StaticArray<Parcel, MAX_REGION_LOTS> Parcels{};
    BorrowedView<const uint8> Owners;
};

[[nodiscard]] bool TryReadSplit(BorrowedView<const uint8> product, SplitView& outSplit) noexcept
{
    GenerationByteReader reader(product);
    outSplit.Width = reader.ReadUInt16();
    outSplit.Depth = reader.ReadUInt16();
    outSplit.Street = reader.ReadUInt16();
    outSplit.Block = reader.ReadUInt16();
    const uint8 rule = reader.ReadUInt8();
    outSplit.Failure.Conflict = ReadPoint(reader);
    outSplit.Failure.Slot = reader.ReadUInt16();
    outSplit.Failure.Frontage = reader.ReadUInt16();
    outSplit.Count = reader.ReadUInt8();
    if (outSplit.Count > MAX_REGION_LOTS || rule > static_cast<uint8>(RegionFailure::Frontage) ||
        outSplit.Width > MAX_BUILDING_AXIS || outSplit.Depth > MAX_BUILDING_AXIS)
    {
        return false;
    }
    outSplit.Failure.Rule = static_cast<RegionFailure>(rule);
    for (usize i = 0; i < outSplit.Count; ++i)
    {
        Parcel& parcel = outSplit.Parcels[i];
        parcel.Key = ReadPoint(reader);
        parcel.Use = reader.ReadUInt8() == 0 ? RegionLotUse::Buildable : RegionLotUse::Interior;
        parcel.Frontage = reader.ReadUInt16();
        if (parcel.Key.X >= outSplit.Width || parcel.Key.Z >= outSplit.Depth)
        {
            return false;
        }
    }
    const usize cells = static_cast<usize>(outSplit.Width) * outSplit.Depth;
    if (reader.HasFailed() == true || reader.GetRemainingSize() != cells)
    {
        return false;
    }
    outSplit.Owners = {product.GetDataOrNull() + (product.GetSize() - cells), cells};
    for (const uint8 owner : outSplit.Owners)
    {
        if (owner != NO_LOT && owner >= outSplit.Count)
        {
            return false;
        }
    }
    return true;
}

/// Distance along the street from an anchor to the nearest street cell a parcel fronts.
[[nodiscard]] uint32
MeasureReach(const SplitView& split, usize parcel, PlanPoint anchor, PlanPoint from, PlanPoint to) noexcept
{
    uint32 nearest = ~uint32{0};
    for (int32 z = from.Z; z <= to.Z; ++z)
    {
        for (int32 x = from.X; x <= to.X; ++x)
        {
            constexpr usize NEIGHBORS = 4;
            constexpr StaticArray<int32, NEIGHBORS> OFFSET_X{{1, 0, -1, 0}};
            constexpr StaticArray<int32, NEIGHBORS> OFFSET_Z{{0, 1, 0, -1}};
            for (usize i = 0; i < NEIGHBORS; ++i)
            {
                const int32 column = x + OFFSET_X[i];
                const int32 row = z + OFFSET_Z[i];
                if (column < 0 || row < 0 || column >= split.Width || row >= split.Depth ||
                    split.Owners[static_cast<usize>(row) * split.Width + static_cast<usize>(column)] != parcel)
                {
                    continue;
                }
                const int32 distance = (x - anchor.X) + (z - anchor.Z);
                const uint32 length = static_cast<uint32>(distance < 0 ? -distance : distance);
                nearest = length < nearest ? length : nearest;
            }
        }
    }
    return nearest;
}

[[nodiscard]] bool
TryReadResolution(GenerationByteReader& inoutReader, RegionResolution& outResolution, uint16& outStyle) noexcept
{
    outResolution.Assignment = inoutReader.ReadUInt16();
    outResolution.Anchor = inoutReader.ReadUInt16();
    outStyle = inoutReader.ReadUInt16();
    const uint8 failure = inoutReader.ReadUInt8();
    outResolution.Failure = static_cast<RegionFailure>(failure);
    outResolution.Candidates = inoutReader.ReadUInt16();
    outResolution.Comparisons = inoutReader.ReadUInt16();
    outResolution.Lot = inoutReader.ReadUInt16();
    outResolution.Other = inoutReader.ReadUInt16();
    return inoutReader.HasFailed() == false && (failure == static_cast<uint8>(RegionFailure::None) ||
                                                (failure >= static_cast<uint8>(RegionFailure::AnchorMissing) &&
                                                 failure <= static_cast<uint8>(RegionFailure::AnchorContested)));
}
} // namespace

GenerationStatus SplitRegionBlock(BorrowedView<const uint8> parameters, GenerationByteWriter& outProduct) noexcept
{
    GenerationByteReader reader(parameters);
    Split split;
    split.Width = reader.ReadUInt16();
    split.Depth = reader.ReadUInt16();
    split.Street = reader.ReadUInt16();
    split.From = ReadPoint(reader);
    split.To = ReadPoint(reader);
    split.Block = reader.ReadUInt16();
    split.MinimumFrontage = reader.ReadUInt16();
    split.MaximumDepth = reader.ReadUInt16();
    const usize authored = reader.ReadUInt8();
    if (reader.HasFailed() == true || split.Width > MAX_BUILDING_AXIS || split.Depth > MAX_BUILDING_AXIS ||
        split.MinimumFrontage == 0 || split.MaximumDepth == 0)
    {
        return GenerationStatus::InvalidInput;
    }
    const usize cells = static_cast<usize>(split.Width) * split.Depth;
    if (split.Cells.TryResize(cells) == false || split.Owners.TryResize(cells, NO_LOT) == false)
    {
        return GenerationStatus::OutOfMemory;
    }
    for (uint8& cell : split.Cells)
    {
        cell = reader.ReadUInt8();
    }
    GenerationStatus status = GenerationStatus::Success;
    if (authored != 0)
    {
        status = ReadPartition(reader, authored, split);
    }
    else if (split.Street != 0)
    {
        for (int32 side = -1; side <= 1; side += 2)
        {
            if (status == GenerationStatus::Success)
            {
                status = CutSide(split, side);
            }
        }
        if (status == GenerationStatus::Success)
        {
            status = CollectRemainders(split);
        }
    }
    if (status != GenerationStatus::Success)
    {
        return status;
    }
    if (reader.IsAtEnd() == false)
    {
        return GenerationStatus::InvalidInput;
    }
    MeasureParcels(split);
    status = CheckConnected(split);
    if (status != GenerationStatus::Success)
    {
        return status;
    }
    SortParcels(split);
    outProduct.WriteUInt16(split.Width);
    outProduct.WriteUInt16(split.Depth);
    outProduct.WriteUInt16(split.Street);
    outProduct.WriteUInt16(split.Block);
    outProduct.WriteUInt8(static_cast<uint8>(split.Failure.Rule));
    WritePoint(split.Failure.Conflict, outProduct);
    outProduct.WriteUInt16(split.Failure.Slot);
    outProduct.WriteUInt16(split.Failure.Frontage);
    outProduct.WriteUInt8(static_cast<uint8>(split.Parcels.GetSize()));
    for (const Parcel& parcel : split.Parcels)
    {
        WritePoint(parcel.Key, outProduct);
        outProduct.WriteUInt8(parcel.Use == RegionLotUse::Buildable ? 0 : 1);
        outProduct.WriteUInt16(parcel.Frontage);
    }
    for (const uint8 owner : split.Owners)
    {
        outProduct.WriteUInt8(owner);
    }
    return Finish(outProduct);
}

// Thanks to Markus Lipp, Daniel Scherzer, Peter Wonka and Michael Wimmer, "Interactive Modeling of City Layouts using
// Layers of Procedural Content", Computer Graphics Forum 30(2), pp. 345-354, 2011, section 5,
// https://doi.org/10.1111/j.1467-8659.2011.01865.x. They store an edit apart from the layout with a target and an
// anchor, and look the target up again when the layout is regenerated. Ludus keeps the separate storage and the anchor.
// It replaces their choice of the closest matching element with declared conditions that must select exactly one lot,
// so a missing or ambiguous match is reported and never settled by proximity.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): parameters, then inputs in stage order.
GenerationStatus ResolveRegionAssignments(BorrowedView<const uint8> parameters,
                                          BorrowedView<const uint8> lots,
                                          GenerationByteWriter& outProduct) noexcept
{
    SplitView split;
    if (TryReadSplit(lots, split) == false)
    {
        return GenerationStatus::InvalidInput;
    }
    GenerationByteReader reader(parameters);
    const PlanPoint from = ReadPoint(reader);
    const PlanPoint to = ReadPoint(reader);
    const usize count = reader.ReadUInt8();
    if (count > MAX_REGION_ASSIGNMENTS)
    {
        return GenerationStatus::InvalidInput;
    }
    StaticArray<bool, MAX_REGION_LOTS> isBound{};
    outProduct.WriteUInt8(static_cast<uint8>(count));
    for (usize i = 0; i < count; ++i)
    {
        RegionResolution result;
        result.Assignment = reader.ReadUInt16();
        result.Anchor = reader.ReadUInt16();
        const PlanPoint anchor = ReadPoint(reader);
        const uint16 style = reader.ReadUInt16();
        const bool isExplicit = reader.ReadUInt8() == static_cast<uint8>(RegionBinding::ExplicitLot);
        const uint16 slot = reader.ReadUInt16();
        const uint16 reach = reader.ReadUInt16();
        const uint16 frontage = reader.ReadUInt16();
        usize bound = 0;
        for (usize parcel = 0; parcel < split.Count; ++parcel)
        {
            const Parcel& candidate = split.Parcels[parcel];
            ++result.Comparisons;
            const bool isMatch = candidate.Use == RegionLotUse::Buildable &&
                                 (isExplicit == true ? GetRegionSlot(candidate.Key) == slot
                                                     : candidate.Frontage >= frontage &&
                                                           MeasureReach(split, parcel, anchor, from, to) <= reach);
            if (isMatch == false)
            {
                continue;
            }
            if (result.Candidates == 0)
            {
                bound = parcel;
                result.Lot = GetRegionSlot(candidate.Key);
            }
            else if (result.Candidates == 1)
            {
                result.Other = GetRegionSlot(candidate.Key);
            }
            ++result.Candidates;
        }
        if (result.Candidates == 0)
        {
            result.Failure = RegionFailure::AnchorMissing;
        }
        else if (result.Candidates > 1)
        {
            result.Failure = RegionFailure::AnchorAmbiguous;
        }
        else if (isBound[bound] == true)
        {
            result.Failure = RegionFailure::AnchorContested;
        }
        else
        {
            isBound[bound] = true;
        }
        outProduct.WriteUInt16(result.Assignment);
        outProduct.WriteUInt16(result.Anchor);
        outProduct.WriteUInt16(style);
        outProduct.WriteUInt8(static_cast<uint8>(result.Failure));
        outProduct.WriteUInt16(result.Candidates);
        outProduct.WriteUInt16(result.Comparisons);
        outProduct.WriteUInt16(result.Lot);
        outProduct.WriteUInt16(result.Other);
    }
    return reader.IsAtEnd() == true ? Finish(outProduct) : GenerationStatus::InvalidInput;
}

bool TryReadRegionLots(BorrowedView<const uint8> product, RegionPlan& inoutPlan) noexcept
{
    SplitView split;
    if (TryReadSplit(product, split) == false)
    {
        return false;
    }
    inoutPlan.Lots.Clear();
    for (usize i = 0; i < split.Count; ++i)
    {
        const Parcel& parcel = split.Parcels[i];
        RegionLot lot;
        lot.Identity = {0, split.Block, GetRegionSlot(parcel.Key)};
        lot.Use = parcel.Use;
        lot.Street = parcel.Use == RegionLotUse::Buildable ? split.Street : uint16{0};
        lot.Frontage = parcel.Frontage;
        for (usize cell = 0; cell < split.Owners.GetSize(); ++cell)
        {
            if (split.Owners[cell] == i && lot.Cells.TryAdd({static_cast<uint16>(cell % split.Width),
                                                             static_cast<uint16>(cell / split.Width)}) == false)
            {
                return false;
            }
        }
        if (inoutPlan.Lots.TryAdd(foundation::Move(lot)) == false)
        {
            return false;
        }
    }
    if (split.Failure.Rule != RegionFailure::None)
    {
        inoutPlan.Failure = split.Failure.Rule;
        inoutPlan.Subject = split.Street;
        inoutPlan.Related = split.Failure.Slot;
        inoutPlan.Frontage = split.Failure.Frontage;
        inoutPlan.Conflict = split.Failure.Conflict;
    }
    return true;
}

bool TryReadRegionResolutions(BorrowedView<const uint8> product, RegionPlan& inoutPlan) noexcept
{
    GenerationByteReader reader(product);
    const usize count = reader.ReadUInt8();
    inoutPlan.Resolutions.Clear();
    for (usize i = 0; i < count; ++i)
    {
        RegionResolution resolution;
        uint16 style = 0;
        if (TryReadResolution(reader, resolution, style) == false || inoutPlan.Resolutions.TryAdd(resolution) == false)
        {
            return false;
        }
        if (resolution.Failure == RegionFailure::None)
        {
            for (RegionLot& lot : inoutPlan.Lots)
            {
                if (lot.Use == RegionLotUse::Buildable && lot.Identity.Slot == resolution.Lot)
                {
                    lot.Assignment = resolution.Assignment;
                    lot.Style = style;
                }
            }
        }
        else if (inoutPlan.Failure == RegionFailure::None)
        {
            inoutPlan.Failure = resolution.Failure;
            inoutPlan.Subject = resolution.Anchor;
            inoutPlan.Related = resolution.Assignment;
        }
    }
    return reader.IsAtEnd();
}
} // namespace ludus::content::procedural::internal
