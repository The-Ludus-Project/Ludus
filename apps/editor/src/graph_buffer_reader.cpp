#include "internal/graph_buffer_reader.h"

#include <ludus/foundation/base/core.h>
#include <ludus/foundation/math/scalar.hpp>

namespace ludus::editor
{
using namespace foundation;
namespace rhi = graphics::rhi;

usize GraphBufferReader::getSliceBytes(usize slice) const noexcept
{
    return math::Min(SLICE_BYTES, mByteCount - slice * SLICE_BYTES);
}

rhi::RasterStatus GraphBufferReader::Request(rhi::DeviceHandle device, rhi::BufferHandle buffer, usize byteCount)
{
    if (IsBusy() == true || byteCount == 0 || byteCount % sizeof(uint32) != 0 || byteCount > MAX_SLICES * SLICE_BYTES)
    {
        return rhi::RasterStatus::InvalidDescription;
    }
    mDevice = device;
    mByteCount = byteCount;
    while (mSliceCount * SLICE_BYTES < byteCount)
    {
        const rhi::RasterStatus status = rhi::RequestBufferReadback(device,
                                                                    buffer,
                                                                    mSliceCount * SLICE_BYTES,
                                                                    getSliceBytes(mSliceCount),
                                                                    mTickets[mSliceCount]);
        if (status != rhi::RasterStatus::Ready && status != rhi::RasterStatus::Pending)
        {
            Reset();
            return status;
        }
        ++mSliceCount;
    }
    return rhi::RasterStatus::Pending;
}

rhi::RasterStatus GraphBufferReader::Poll(QByteArray& outBytes)
{
    if (IsBusy() == false)
    {
        return rhi::RasterStatus::NotReady;
    }
    for (usize slice = 0; slice < mSliceCount; ++slice)
    {
        const rhi::RasterStatus status = rhi::GetStatus(mDevice, mTickets[slice]);
        if (status == rhi::RasterStatus::Pending)
        {
            return status;
        }
        if (status != rhi::RasterStatus::Ready)
        {
            Reset();
            return status;
        }
    }
    QByteArray bytes(static_cast<qsizetype>(mByteCount), Qt::Uninitialized);
    rhi::RasterStatus status = rhi::RasterStatus::Ready;
    for (usize slice = 0; slice < mSliceCount && status == rhi::RasterStatus::Ready; ++slice)
    {
        status = rhi::CopyReadback(mDevice,
                                   mTickets[slice],
                                   reinterpret_cast<uint8*>(bytes.data()) + slice * SLICE_BYTES,
                                   getSliceBytes(slice));
    }
    Reset();
    if (status == rhi::RasterStatus::Ready)
    {
        outBytes = Move(bytes);
    }
    return status;
}

void GraphBufferReader::Reset() noexcept
{
    for (usize slice = 0; slice < mSliceCount; ++slice)
    {
        static_cast<void>(rhi::Release(mDevice, mTickets[slice]));
    }
    mSliceCount = 0;
}
} // namespace ludus::editor
