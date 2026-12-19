#pragma once

#include <ludus/foundation/base/core.h>
#include <ludus/graphics/rhi/lifetime.h>

#include <QDebug>
#include <QElapsedTimer>
#include <QString>
#include <QThread>

namespace raster_capture
{
using namespace ludus::foundation;
namespace rhi = ludus::graphics::rhi;
using Status = rhi::RasterStatus;
constexpr int64 WAIT_LIMIT_MILLISECONDS = 60000;

LUDUS_INLINE bool IsPending(Status status) noexcept
{
    return status == Status::Pending || status == Status::NotReady;
}

template <typename Operation>
bool WaitFor(rhi::DeviceHandle device, const char* name, Operation operation)
{
    QElapsedTimer timer;
    timer.start();
    Status status;
    do
    {
        const Status lifetime = rhi::PollLifetime(device);
        if (lifetime != Status::Ready && IsPending(lifetime) == false)
        {
            qCritical() << name << "device polling failed" << static_cast<uint32>(lifetime);
            return false;
        }
        status = operation();
        if (status == Status::Ready)
        {
            return true;
        }
        QThread::msleep(1);
    } while (IsPending(status) == true && timer.elapsed() < WAIT_LIMIT_MILLISECONDS);
    qCritical() << name << "failed or timed out with raster status" << static_cast<uint32>(status);
    return false;
}

bool SaveTexture(rhi::DeviceHandle device,
                 rhi::TextureHandle texture,
                 uint32 width,
                 uint32 height,
                 const QString& path);

#if defined(RASTER_CAPTURE_PIXEL_GRID)
bool PresentPixelGrid(rhi::DeviceHandle device, rhi::TextureHandle texture, uint32 width, uint32 height);
#endif
} // namespace raster_capture
