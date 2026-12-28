#include "internal/buffer_pool.hpp"

#include <ludus/foundation/base/core.h>

namespace ludus::runtime::world_data::internal
{
using graphics::rhi::RasterStatus;

BufferPool::BufferPool(graphics::rhi::DeviceHandle device) noexcept : mDevice(device) {}

BufferPool::~BufferPool() noexcept
{
    for (Entry& entry : mEntries)
    {
        LUDUS_ASSERT(entry.LeaseCount == 0);
        if (entry.IsOccupied == true)
        {
            tryDestroy(entry);
        }
    }
}

bool BufferPool::TryReserve(usize entryCount) noexcept
{
    return mEntries.TryResize(entryCount);
}

RasterStatus BufferPool::Create(BorrowedView<const uint8> bytes, usize& outEntry) noexcept
{
    for (usize i = 0; i < mEntries.GetSize(); ++i)
    {
        Entry& entry = mEntries[i];
        if (entry.IsOccupied == true)
        {
            continue;
        }
        const RasterStatus status = graphics::rhi::CreateBuffer(mDevice,
                                                                {graphics::rhi::BufferRole::Storage, bytes.GetSize()},
                                                                bytes,
                                                                entry.Buffer);
        if (status == RasterStatus::Ready || status == RasterStatus::Pending)
        {
            entry.ByteSize = bytes.GetSize();
            entry.IsOccupied = true;
            entry.IsRetired = false;
            mResidentBytes += bytes.GetSize();
            outEntry = i;
        }
        return status;
    }
    return RasterStatus::CapacityExceeded;
}

void BufferPool::Retire(usize entry) noexcept
{
    LUDUS_ASSERT(mEntries[entry].IsOccupied == true);
    mEntries[entry].IsRetired = true;
    if (mEntries[entry].LeaseCount == 0)
    {
        tryDestroy(mEntries[entry]);
    }
}

void BufferPool::Sweep() noexcept
{
    for (Entry& entry : mEntries)
    {
        if (entry.IsOccupied == true && entry.IsRetired == true && entry.LeaseCount == 0)
        {
            tryDestroy(entry);
        }
    }
}

void BufferPool::Abandon() noexcept
{
    for (Entry& entry : mEntries)
    {
        entry.Buffer = {};
        entry.ByteSize = 0;
        entry.IsOccupied = false;
        entry.IsRetired = false;
    }
    mResidentBytes = 0;
}

void BufferPool::AddLease(usize entry) noexcept
{
    ++mEntries[entry].LeaseCount;
}

void BufferPool::RemoveLease(usize entry) noexcept
{
    LUDUS_ASSERT(mEntries[entry].LeaseCount != 0);
    // A snapshot can end while a frame is open, when the device refuses to destroy. Sweep handles it.
    --mEntries[entry].LeaseCount;
}

bool BufferPool::IsLeased(usize entry) const noexcept
{
    return mEntries[entry].LeaseCount != 0;
}

graphics::rhi::BufferHandle BufferPool::GetBuffer(usize entry) const noexcept
{
    return mEntries[entry].Buffer;
}

usize BufferPool::GetByteSize(usize entry) const noexcept
{
    return mEntries[entry].ByteSize;
}

uint64 BufferPool::GetResidentBytes() const noexcept
{
    return mResidentBytes;
}

uint64 BufferPool::GetRetiredBytes() const noexcept
{
    uint64 bytes = 0;
    for (const Entry& entry : mEntries)
    {
        bytes += entry.IsOccupied == true && entry.IsRetired == true ? entry.ByteSize : 0;
    }
    return bytes;
}

void BufferPool::tryDestroy(Entry& inoutEntry) noexcept
{
    // An open frame refuses. A lost or replaced device has no buffer left to destroy.
    if (graphics::rhi::Destroy(mDevice, inoutEntry.Buffer) == RasterStatus::InvalidState)
    {
        return;
    }
    mResidentBytes -= inoutEntry.ByteSize;
    inoutEntry.Buffer = {};
    inoutEntry.ByteSize = 0;
    inoutEntry.IsOccupied = false;
    inoutEntry.IsRetired = false;
}
} // namespace ludus::runtime::world_data::internal
