#include "internal/stream.hpp"

#include <ludus/foundation/base/byte_order.hpp>
#include <ludus/foundation/base/core.h>

#include <ludus/foundation/memory/allocation_domain.hpp>

#include <cstring>

namespace ludus::runtime::world_data::internal
{
namespace
{
using graphics::rhi::RasterStatus;

/// Smallest row allocation of a buffer, so small counts grow without a new buffer per row.
constexpr usize MIN_ROW_ALLOCATION = 16;

[[nodiscard]] usize GetSmaller(usize left, usize right) noexcept
{
    return left < right ? left : right;
}

[[nodiscard]] usize GetLarger(usize left, usize right) noexcept
{
    return left > right ? left : right;
}

/// Buffer size for a number of rows, rounded up to the header's 16 bytes as storage rows are.
[[nodiscard]] usize GetBufferBytes(usize rows, usize stride) noexcept
{
    const usize bytes = WORLD_DATA_RECORDS_OFFSET + rows * stride;
    return (bytes + WORLD_DATA_RECORDS_OFFSET - 1) / WORLD_DATA_RECORDS_OFFSET * WORLD_DATA_RECORDS_OFFSET;
}

void WriteHeader(const RecordsIdentity& identity, uint8* bytes) noexcept
{
    constexpr uint32 WORD_BITS = 32;
    const WorldDataBufferHeader header
    {
        .ActiveCount = static_cast<uint32>(identity.ActiveCount),
        .Capacity = static_cast<uint32>(identity.Capacity),
        .RevisionLow = static_cast<uint32>(identity.Version),
        .RevisionHigh = static_cast<uint32>(identity.Version >> WORD_BITS),
    };
    const foundation::StaticArray<uint32, sizeof(WorldDataBufferHeader) / sizeof(uint32)> words{
        {header.ActiveCount, header.Capacity, header.RevisionLow, header.RevisionHigh}};
    for (usize i = 0; i < words.GetSize(); ++i)
    {
        LUDUS_REQUIRE(foundation::TryWriteLittleEndian(words[i], {bytes + i * sizeof(uint32), sizeof(uint32)}));
    }
}

/// Whether an expanded version matches the entities of an earlier one. An entity without elements can join or
/// leave without a remap, because no row changes its owner.
[[nodiscard]] bool HasSameMembers(const WorldDataRecords& records, const RowMembers& members) noexcept
{
    if (records.Members.GetSize() != members.Members.GetSize())
    {
        return false;
    }
    for (usize i = 0; i < members.Members.GetSize(); ++i)
    {
        if (records.Members[i].Key.View() != members.Members[i].Key.View())
        {
            return false;
        }
    }
    return true;
}

[[nodiscard]] StreamOutcome Wait(WorldDataPublicationWait wait) noexcept
{
    return { .Wait = wait };
}
} // namespace

bool RecordsIdentity::HasSameRows(const RecordsIdentity& other) const noexcept
{
    return Activation == other.Activation && LayoutKey == other.LayoutKey && Stride == other.Stride &&
           Capacity == other.Capacity;
}

RecordsIdentity GetIdentity(const WorldDataRecords& records) noexcept
{
    return
    {
        .Version = records.Version,
        .Activation = records.Activation,
        .LayoutKey = records.LayoutKey,
        .Stride = records.Stride,
        .Capacity = records.Capacity,
        .ActiveCount = records.GetActiveCount(),
    };
}

usize GetActiveBytes(const RecordsIdentity& identity) noexcept
{
    return WORLD_DATA_RECORDS_OFFSET + identity.ActiveCount * identity.Stride;
}

StreamLease::StreamLease(const foundation::SharedPtr<BufferPool>& pool,
                         usize entry,
                         const RecordsIdentity& identity,
                         const foundation::SharedPtr<const RowMembers>& members) noexcept
    : Pool(pool), Entry(entry), Identity(identity), Members(members)
{
    Pool->AddLease(Entry);
}

StreamLease::~StreamLease() noexcept
{
    Pool->RemoveLease(Entry);
}

bool PublicationStream::Observe(const WorldDataRecords& records) noexcept
{
    const RecordsIdentity identity = GetIdentity(records);
    if (identity == mObserved)
    {
        return true;
    }
    const bool isNext =
        mObserved.Version != 0 && identity.HasSameRows(mObserved) == true && identity.Version == mObserved.Version + 1;
    const bool isRegrouped =
        isNext == true && records.IsExpanded == true && HasSameMembers(records, *mMembers) == false;
    if (isNext == false || records.IsRemapped == true || isRegrouped == true)
    {
        foundation::SharedPtr<RowMembers> members;
        if (foundation::TryMakeShared(foundation::GetSystemAllocationDomain(), members) !=
                foundation::OwnershipStatus::Ok ||
            members->Members.TryAddRange(records.Members) == false ||
            members->Elements.TryAddRange(records.Elements) == false)
        {
            // Nothing tracks this version, so the next one must count as skipped.
            mObserved = {};
            markAll();
            return false;
        }
        members->IsExpanded = records.IsExpanded;
        mMembers = members;
    }
    if (isNext == false)
    {
        markAll();
    }
    else
    {
        for (Copy& copy : mCopies)
        {
            copy.Changed.Add(records.ChangedRows);
        }
        for (Backing& backing : mBackings)
        {
            if (backing.IsOccupied == true)
            {
                backing.Changed.Add(records.ChangedRows);
            }
        }
    }
    mObserved = identity;
    return true;
}

void PublicationStream::markAll() noexcept
{
    for (Copy& copy : mCopies)
    {
        copy.Changed.SetAll();
    }
    for (Backing& backing : mBackings)
    {
        backing.Changed.SetAll();
    }
}

bool PublicationStream::TryCapture(const WorldDataRecords& records) noexcept
{
    Copy& copy = mCopies[mWaiting];
    LUDUS_ASSERT(GetIdentity(records) == mObserved);
    if (copy.Identity == mObserved)
    {
        return true;
    }
    if (copy.Bytes.TryResize(GetActiveBytes(mObserved)) == false)
    {
        copy.Identity = {};
        copy.Changed.SetAll();
        return false;
    }
    const usize stride = mObserved.Stride;
    const auto copyRows = [&](usize first, usize count) noexcept {
        const usize active = mObserved.ActiveCount;
        if (first < active && count != 0)
        {
            std::memcpy(copy.Bytes.GetData() + WORLD_DATA_RECORDS_OFFSET + first * stride,
                        records.Bytes.GetDataOrNull() + first * stride,
                        GetSmaller(count, active - first) * stride);
        }
    };
    if (copy.Changed.IsAll() == true)
    {
        copyRows(0, mObserved.ActiveCount);
    }
    for (const WorldDataRange& range : copy.Changed.GetRanges())
    {
        copyRows(range.First, range.Count);
    }
    copy.Changed.Clear();
    copy.Identity = mObserved;
    copy.Members = mMembers;
    WriteHeader(mObserved, copy.Bytes.GetData());
    return true;
}

void PublicationStream::Freeze() noexcept
{
    LUDUS_ASSERT(mTransfer.State == Phase::Idle);
    mLease.Reset();
    mWaiting = 1 - mWaiting;
}

const RecordsIdentity& PublicationStream::GetWaiting() const noexcept
{
    return mCopies[mWaiting].Identity;
}

const RecordsIdentity& PublicationStream::GetFrozen() const noexcept
{
    return mCopies[1 - mWaiting].Identity;
}

const LeaseOwner& PublicationStream::GetLease() const noexcept
{
    return mLease;
}

StreamOutcome PublicationStream::Advance(UploadContext& inoutContext, const LeaseOwner& drawable) noexcept
{
    if (mLease.Get() != nullptr)
    {
        return {};
    }
    switch (mTransfer.State)
    {
        case Phase::Creating:
            return pollCreation(inoutContext);
        case Phase::Writing:
            return write(inoutContext);
        case Phase::Idle:
            break;
    }
    return tryReuse(inoutContext, drawable) == true ? StreamOutcome{} : start(inoutContext, drawable);
}

/// Find the next transfer at or after the cursor: the header or changed rows, joined across short gaps.
PublicationStream::ByteSpan
PublicationStream::findSpan(const RowRanges& rows, usize cursor, const UploadContext& context) const noexcept
{
    const RecordsIdentity& identity = GetFrozen();
    const WorldDataRange every{ .First = 0, .Count = identity.ActiveCount };
    const BorrowedView<const WorldDataRange> ranges =
        rows.IsAll() == true ? BorrowedView<const WorldDataRange>{&every, 1} : rows.GetRanges();
    ByteSpan result;
    bool isFound = false;
    // Returns false once the transfer is complete.
    const auto extend = [&](usize spanBegin, usize spanEnd) noexcept {
        if (spanEnd <= cursor || spanBegin >= spanEnd)
        {
            return true;
        }
        const usize begin = GetLarger(spanBegin, cursor);
        if (isFound == false)
        {
            isFound = true;
            result = { .Begin = begin, .End = GetSmaller(spanEnd, begin + context.TransferBytes) };
        }
        else if (begin <= result.End + context.Description.MergeBytes && begin < result.Begin + context.TransferBytes)
        {
            result.End = GetSmaller(spanEnd, result.Begin + context.TransferBytes);
        }
        else
        {
            return false;
        }
        return result.End == spanEnd;
    };
    bool isOpen = extend(0, WORLD_DATA_RECORDS_OFFSET);
    for (usize i = 0; i < ranges.GetSize() && isOpen == true; ++i)
    {
        const usize first = GetSmaller(ranges[i].First, identity.ActiveCount);
        const usize count = GetSmaller(ranges[i].Count, identity.ActiveCount - first);
        const usize begin = WORLD_DATA_RECORDS_OFFSET + first * identity.Stride;
        isOpen = extend(begin, begin + count * identity.Stride);
    }
    return result;
}

usize PublicationStream::measure(const RowRanges& rows, const UploadContext& context) const noexcept
{
    // A transfer is worth as many bytes as findSpan writes to avoid one.
    usize cost = 0;
    for (ByteSpan span = findSpan(rows, 0, context); span.End != 0; span = findSpan(rows, span.End, context))
    {
        cost += span.End - span.Begin + context.Description.MergeBytes;
    }
    return cost;
}

bool PublicationStream::tryReuse(UploadContext& inoutContext, const LeaseOwner& drawable) noexcept
{
    if (drawable.Get() != nullptr && drawable->Identity == GetFrozen())
    {
        mLease = drawable;
        ++inoutContext.Counters.ReusedStreams;
        return true;
    }
    // A cancelled snapshot can leave a complete buffer that nothing has drawn.
    for (const Backing& backing : mBackings)
    {
        if (backing.IsOccupied == true && backing.Contents == GetFrozen() && tryLease(inoutContext, backing) == true)
        {
            ++inoutContext.Counters.ReusedStreams;
            return true;
        }
    }
    return false;
}

bool PublicationStream::tryLease(const UploadContext& context, const Backing& backing) noexcept
{
    foundation::SharedPtr<StreamLease> lease;
    if (foundation::TryMakeShared(foundation::GetSystemAllocationDomain(),
                                  lease,
                                  context.Pool,
                                  backing.Entry,
                                  GetFrozen(),
                                  mCopies[1 - mWaiting].Members) != foundation::OwnershipStatus::Ok)
    {
        return false;
    }
    mLease = lease;
    return true;
}

RasterStatus
PublicationStream::requestTransfer(UploadContext& inoutContext, const Backing& target, const ByteSpan& span) noexcept
{
    const RasterStatus status = graphics::rhi::RequestBufferUpdate(inoutContext.Device,
                                                                   inoutContext.Pool->GetBuffer(target.Entry),
                                                                   span.Begin,
                                                                   mCopies[1 - mWaiting].Bytes.GetData() + span.Begin,
                                                                   span.End - span.Begin,
                                                                   mTransfer.Ticket);
    if (status == RasterStatus::Pending)
    {
        mTransfer.IsInFlight = true;
        mTransfer.Cursor = span.End;
        ++inoutContext.TransfersInFlight;
        ++inoutContext.Counters.Transfers;
        inoutContext.Counters.UploadBytes += span.End - span.Begin;
    }
    return status;
}

StreamOutcome PublicationStream::start(UploadContext& inoutContext, const LeaseOwner& drawable) noexcept
{
    const usize requiredBytes = GetActiveBytes(GetFrozen());
    foundation::StaticArray<bool, MAX_BACKINGS_PER_STREAM> isTried{};
    for (;;)
    {
        usize best = MAX_BACKINGS_PER_STREAM;
        usize bestCost = 0;
        for (usize i = 0; i < MAX_BACKINGS_PER_STREAM; ++i)
        {
            const Backing& backing = mBackings[i];
            if (backing.IsOccupied == false || isTried[i] == true ||
                inoutContext.Pool->IsLeased(backing.Entry) == true ||
                inoutContext.Pool->GetByteSize(backing.Entry) < requiredBytes)
            {
                continue;
            }
            const usize cost = measure(backing.Changed, inoutContext);
            if (best == MAX_BACKINGS_PER_STREAM || cost < bestCost)
            {
                best = i;
                bestCost = cost;
            }
        }
        if (best == MAX_BACKINGS_PER_STREAM)
        {
            return create(inoutContext, drawable);
        }
        if (inoutContext.TransfersInFlight >= inoutContext.Description.MaxTransfers)
        {
            ++inoutContext.Counters.TransferSlotWaits;
            return Wait(WorldDataPublicationWait::TransferSlots);
        }
        isTried[best] = true;
        Backing& backing = mBackings[best];
        RowRanges rows = backing.Changed;
        if (inoutContext.Description.ShouldUploadInFull == true)
        {
            rows.SetAll();
        }
        const RasterStatus status = requestTransfer(inoutContext, backing, findSpan(rows, 0, inoutContext));
        if (status == RasterStatus::InvalidState || status == RasterStatus::NotReady)
        {
            // A binding, graph or frame in flight still uses it, or a cancelled transfer has not finished.
            continue;
        }
        if (status == RasterStatus::CapacityExceeded)
        {
            ++inoutContext.Counters.TransferSlotWaits;
            return Wait(WorldDataPublicationWait::TransferSlots);
        }
        mTransfer.Target = best;
        if (status != RasterStatus::Pending)
        {
            return fail(inoutContext, status);
        }
        mTransfer.State = Phase::Writing;
        mTransfer.Taken = rows;
        backing.Contents = {};
        // Versions observed after the frozen one stay owed.
        backing.Changed = mCopies[1 - mWaiting].Changed;
        return Wait(WorldDataPublicationWait::Transfers);
    }
}

StreamOutcome PublicationStream::waitForBacking(UploadContext& inoutContext) const noexcept
{
    ++inoutContext.Counters.BackingWaits;
    return Wait(WorldDataPublicationWait::Backings);
}

StreamOutcome PublicationStream::create(UploadContext& inoutContext, const LeaseOwner& drawable) noexcept
{
    const RecordsIdentity& identity = GetFrozen();
    const usize requiredBytes = GetBufferBytes(identity.ActiveCount, identity.Stride);
    BufferPool& pool = *inoutContext.Pool;
    bool hasBuffer = false;
    usize ownBytes = 0;
    usize occupied = 0;
    usize available = MAX_BACKINGS_PER_STREAM;
    for (usize i = 0; i < MAX_BACKINGS_PER_STREAM; ++i)
    {
        Backing& backing = mBackings[i];
        hasBuffer = hasBuffer == true || backing.IsOccupied == true;
        if (backing.IsOccupied == true && pool.IsLeased(backing.Entry) == false &&
            pool.GetByteSize(backing.Entry) < requiredBytes)
        {
            discard(inoutContext, backing);
        }
        if (backing.IsOccupied == true)
        {
            ++occupied;
            const bool isDrawable =
                drawable.Get() != nullptr && drawable->Pool.Get() == &pool && drawable->Entry == backing.Entry;
            ownBytes += isDrawable == true ? 0 : pool.GetByteSize(backing.Entry);
        }
        else if (available == MAX_BACKINGS_PER_STREAM)
        {
            available = i;
        }
    }
    if (occupied >= inoutContext.Description.BackingsPerStream)
    {
        return waitForBacking(inoutContext);
    }
    // Bytes that end with a view, a capture or a frame in flight.
    const bool isReclaimable = ownBytes != 0 || pool.GetRetiredBytes() != 0;
    const uint64 maxBytes = inoutContext.Description.MaxBufferBytes;
    const uint64 freeBytes = maxBytes > pool.GetResidentBytes() ? maxBytes - pool.GetResidentBytes() : 0;
    if (requiredBytes > freeBytes)
    {
        if (isReclaimable == true)
        {
            return waitForBacking(inoutContext);
        }
        return
        {
            .Cause = WorldDataPublicationCause::Budget,
            .RequiredBytes = pool.GetResidentBytes() + requiredBytes,
            .AllowedBytes = maxBytes,
        };
    }
    // Leave half as much room again once the stream has outgrown a buffer.
    const usize spareRows = hasBuffer == true ? identity.ActiveCount / 2 : 0;
    const usize rows = GetSmaller(GetLarger(identity.ActiveCount + spareRows, MIN_ROW_ALLOCATION), identity.Capacity);
    usize bytes = GetBufferBytes(rows, identity.Stride);
    if (bytes > freeBytes || bytes > inoutContext.MaxStorageBytes)
    {
        bytes = requiredBytes;
    }
    foundation::Array<uint8>& contents = inoutContext.Contents;
    contents.Clear();
    if (contents.TryResize(bytes, uint8{0}) == false)
    {
        return { .Cause = WorldDataPublicationCause::HostMemory, .RequiredBytes = bytes };
    }
    const Copy& copy = mCopies[1 - mWaiting];
    std::memcpy(contents.GetData(), copy.Bytes.GetData(), copy.Bytes.GetSize());
    usize entry = 0;
    const RasterStatus status = pool.Create(contents, entry);
    if (status == RasterStatus::InvalidState ||
        (isReclaimable == true && (status == RasterStatus::CapacityExceeded || status == RasterStatus::OutOfMemory)))
    {
        return waitForBacking(inoutContext);
    }
    if (status != RasterStatus::Ready && status != RasterStatus::Pending)
    {
        const bool isMemory = status == RasterStatus::CapacityExceeded || status == RasterStatus::OutOfMemory;
        return
        {
            .Cause = status == RasterStatus::DeviceLost ? WorldDataPublicationCause::DeviceLost
                     : isMemory == true                 ? WorldDataPublicationCause::DeviceMemory
                                                        : WorldDataPublicationCause::Transfer,
            .RequiredBytes = bytes,
        };
    }
    ++inoutContext.Counters.CreatedBuffers;
    inoutContext.Counters.UploadBytes += bytes;
    mTransfer.State = Phase::Creating;
    mTransfer.Target = available;
    mTransfer.Taken.SetAll();
    mBackings[available] =
    {
        .IsOccupied = true,
        .Entry = entry,
        .Contents = {},
        .Changed = copy.Changed,
    };
    return pollCreation(inoutContext);
}

StreamOutcome PublicationStream::pollCreation(UploadContext& inoutContext) noexcept
{
    const usize entry = mBackings[mTransfer.Target].Entry;
    const RasterStatus status = graphics::rhi::GetStatus(inoutContext.Device, inoutContext.Pool->GetBuffer(entry));
    if (status == RasterStatus::Pending)
    {
        return Wait(WorldDataPublicationWait::Transfers);
    }
    return status == RasterStatus::Ready ? finish(inoutContext) : fail(inoutContext, status);
}

StreamOutcome PublicationStream::write(UploadContext& inoutContext) noexcept
{
    if (mTransfer.IsInFlight == true)
    {
        const RasterStatus status = graphics::rhi::GetStatus(inoutContext.Device, mTransfer.Ticket);
        if (status == RasterStatus::Pending)
        {
            return Wait(WorldDataPublicationWait::Transfers);
        }
        if (status != RasterStatus::Ready)
        {
            return fail(inoutContext, status);
        }
        const RasterStatus released = graphics::rhi::Release(inoutContext.Device, mTransfer.Ticket);
        if (released == RasterStatus::InvalidState)
        {
            // A frame is open. Keep the ticket until the next call.
            return Wait(WorldDataPublicationWait::Transfers);
        }
        mTransfer.Ticket = {};
        mTransfer.IsInFlight = false;
        --inoutContext.TransfersInFlight;
    }
    const ByteSpan span = findSpan(mTransfer.Taken, mTransfer.Cursor, inoutContext);
    if (span.End == 0)
    {
        return finish(inoutContext);
    }
    if (inoutContext.TransfersInFlight >= inoutContext.Description.MaxTransfers)
    {
        ++inoutContext.Counters.TransferSlotWaits;
        return Wait(WorldDataPublicationWait::TransferSlots);
    }
    const RasterStatus status = requestTransfer(inoutContext, mBackings[mTransfer.Target], span);
    switch (status)
    {
        case RasterStatus::Pending:
            return Wait(WorldDataPublicationWait::Transfers);
        case RasterStatus::CapacityExceeded:
            ++inoutContext.Counters.TransferSlotWaits;
            return Wait(WorldDataPublicationWait::TransferSlots);
        case RasterStatus::InvalidState:
        case RasterStatus::NotReady:
            return waitForBacking(inoutContext);
        default:
            return fail(inoutContext, status);
    }
}

StreamOutcome PublicationStream::finish(UploadContext& inoutContext) noexcept
{
    Backing& backing = mBackings[mTransfer.Target];
    if (tryLease(inoutContext, backing) == false)
    {
        // The next Advance tries again. The upload is complete.
        return { .Cause = WorldDataPublicationCause::HostMemory, .RequiredBytes = sizeof(StreamLease) };
    }
    backing.Contents = GetFrozen();
    WorldDataPublicationCounters& counters = inoutContext.Counters;
    counters.FullBytes += GetActiveBytes(GetFrozen());
    if (mTransfer.Taken.IsAll() == true)
    {
        ++counters.FullUploads;
    }
    else
    {
        ++counters.PatchUploads;
    }
    mTransfer = {};
    return {};
}

StreamOutcome PublicationStream::fail(UploadContext& inoutContext, RasterStatus status) noexcept
{
    const usize target = mTransfer.Target;
    const bool isLost = status == RasterStatus::DeviceLost;
    Cancel(inoutContext);
    // The device may have written any part of a failed transfer, and it refuses to write the buffer again.
    if (isLost == false && mBackings[target].IsOccupied == true)
    {
        discard(inoutContext, mBackings[target]);
    }
    return
    {
        .Cause = isLost == true ? WorldDataPublicationCause::DeviceLost : WorldDataPublicationCause::Transfer,
    };
}

void PublicationStream::discard(UploadContext& inoutContext, Backing& inoutBacking) noexcept
{
    inoutContext.Pool->Retire(inoutBacking.Entry);
    inoutBacking = {};
}

void PublicationStream::Cancel(UploadContext& inoutContext) noexcept
{
    mLease.Reset();
    Backing& backing = mBackings[mTransfer.Target];
    if (mTransfer.IsInFlight == true)
    {
        // The write still completes. Until then the device reports the buffer as busy.
        (void)graphics::rhi::Release(inoutContext.Device, mTransfer.Ticket);
        --inoutContext.TransfersInFlight;
    }
    if (mTransfer.State == Phase::Creating)
    {
        discard(inoutContext, backing);
    }
    else if (mTransfer.State == Phase::Writing)
    {
        backing.Changed.Add(mTransfer.Taken);
    }
    mTransfer = {};
}

void PublicationStream::Abandon() noexcept
{
    mLease.Reset();
    mTransfer = {};
    for (Backing& backing : mBackings)
    {
        backing = {};
    }
}

void PublicationStream::Release(UploadContext& inoutContext) noexcept
{
    Cancel(inoutContext);
    for (Backing& backing : mBackings)
    {
        if (backing.IsOccupied == true)
        {
            discard(inoutContext, backing);
        }
    }
}
} // namespace ludus::runtime::world_data::internal
