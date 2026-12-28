#pragma once

#include <ludus/foundation/base/borrowed_view.hpp>
#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/array.hpp>

#include <ludus/graphics/rhi/raster.h>
#include <ludus/runtime/world_data/session.hpp>

namespace ludus::runtime::world_data::internal
{
/// Owner of every buffer a publisher created on one device. Snapshots share it, so their buffers survive the
/// publisher. A retired buffer is destroyed after its last lease ends.
class BufferPool final
{
public:
    explicit BufferPool(graphics::rhi::DeviceHandle device) noexcept;
    ~BufferPool() noexcept;
    BufferPool(const BufferPool&) = delete;
    BufferPool& operator=(const BufferPool&) = delete;

    /// Allocate the bookkeeping for a fixed number of buffers.
    [[nodiscard]] bool TryReserve(usize entryCount) noexcept;
    /// Create a storage buffer with complete contents.
    /// @param bytes Initial contents. Their size is the buffer's.
    /// @param outEntry Entry, written on Ready or Pending.
    /// @return CapacityExceeded when every entry is used, otherwise the device's status.
    [[nodiscard]] graphics::rhi::RasterStatus Create(BorrowedView<const uint8> bytes, usize& outEntry) noexcept;
    /// Destroy a buffer once nothing leases it.
    void Retire(usize entry) noexcept;
    /// Destroy retired buffers whose leases ended. Call between frames.
    void Sweep() noexcept;
    /// Forget the buffers of a lost device.
    void Abandon() noexcept;

    void AddLease(usize entry) noexcept;
    void RemoveLease(usize entry) noexcept;
    [[nodiscard]] bool IsLeased(usize entry) const noexcept;
    [[nodiscard]] graphics::rhi::BufferHandle GetBuffer(usize entry) const noexcept;
    [[nodiscard]] usize GetByteSize(usize entry) const noexcept;
    [[nodiscard]] uint64 GetResidentBytes() const noexcept;
    /// Bytes of retired buffers, which become free when their leases end.
    [[nodiscard]] uint64 GetRetiredBytes() const noexcept;

private:
    struct Entry final
    {
        graphics::rhi::BufferHandle Buffer;
        usize ByteSize = 0;
        usize LeaseCount = 0;
        bool IsOccupied = false;
        bool IsRetired = false;
    };

    void tryDestroy(Entry& inoutEntry) noexcept;

    graphics::rhi::DeviceHandle mDevice;
    foundation::Array<Entry> mEntries;
    uint64 mResidentBytes = 0;
};
} // namespace ludus::runtime::world_data::internal
