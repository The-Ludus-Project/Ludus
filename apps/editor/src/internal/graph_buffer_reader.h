#pragma once

#include <ludus/foundation/base/types.h>

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/graphics/rhi/device.h>
#include <ludus/graphics/rhi/lifetime.h>
#include <ludus/graphics/rhi/raster.h>

#include <QByteArray>

namespace ludus::editor
{
/// @brief Copies one whole GPU buffer in coherent slices without waiting.
///
/// Every slice is ordered in one call, so all bytes come from one completed submission. GUI thread only.
class GraphBufferReader final
{
public:
    /// Most bytes of one read: each of the device's readback slices holds SLICE_BYTES.
    static constexpr foundation::usize SLICE_BYTES = foundation::usize{256} * 1024;
    static constexpr foundation::usize MAX_SLICES = 4;

    /// Order a copy. Call only between frames that write the buffer.
    /// @param byteCount Positive multiple of four, at most MAX_SLICES * SLICE_BYTES.
    /// @return Pending when ordered. CapacityExceeded or NotReady leaves nothing outstanding; retry on a later turn.
    /// InvalidDescription when a read is outstanding or byteCount is out of range; otherwise the device's status.
    [[nodiscard]] graphics::rhi::RasterStatus
    Request(graphics::rhi::DeviceHandle device, graphics::rhi::BufferHandle buffer, foundation::usize byteCount);
    /// @param outBytes Receives the buffer's bytes when Ready; otherwise unchanged.
    /// @return Ready once per read, Pending while it is outstanding, NotReady when none is, or the failed copy's
    /// status. Everything but Pending leaves nothing outstanding.
    [[nodiscard]] graphics::rhi::RasterStatus Poll(QByteArray& outBytes);
    [[nodiscard]] bool IsBusy() const noexcept
    {
        return mSliceCount > 0;
    }
    /// Drop an outstanding read. Call before the device is destroyed.
    void Reset() noexcept;

private:
    [[nodiscard]] foundation::usize getSliceBytes(foundation::usize slice) const noexcept;

    graphics::rhi::DeviceHandle mDevice{};
    foundation::StaticArray<graphics::rhi::ReadbackTicket, MAX_SLICES> mTickets{};
    foundation::usize mSliceCount = 0;
    foundation::usize mByteCount = 0;
};
} // namespace ludus::editor
