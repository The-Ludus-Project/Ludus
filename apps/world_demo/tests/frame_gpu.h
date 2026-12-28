#pragma once
// Headless device, bounded waits and image readback shared by the FrameRenderer pixel tests.
#include "internal/frame_renderer.h"
#include <catch2/catch_test_macros.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/graphics/rhi/lifetime.h>
#include <ludus/graphics/rhi/raster.h>
namespace ludus::world_demo
{
namespace rhi = graphics::rhi;
inline constexpr usize BYTES_PER_PIXEL = 4;
inline constexpr uint32 STAGING_ROW_ALIGNMENT = 256;
// Every asynchronous GPU step must finish well inside this bound.
inline constexpr uint64 TIMEOUT_NANOSECONDS = 15 * foundation::time::NANOSECONDS_PER_SECOND;
struct Gpu final
{
    rhi::DeviceHandle Device;
    rhi::SurfaceHandle Surface;
    bool HasDevice = false;
    ~Gpu()
    {
        if (HasDevice == true)
        {
            (void)rhi::DestroyDevice(Device);
        }
    }
};
// Poll an asynchronous step to completion, servicing RHI lifetime between polls.
template <typename Poll>
rhi::RasterStatus WaitFor(const Gpu& gpu, Poll poll)
{
    const uint64 started = foundation::time::NowTicks();
    while (foundation::time::NowTicks() - started < TIMEOUT_NANOSECONDS)
    {
        (void)rhi::PollLifetime(gpu.Device);
        const rhi::RasterStatus status = poll();
        if (status != rhi::RasterStatus::Pending && status != rhi::RasterStatus::NotReady)
        {
            return status;
        }
    }
    return rhi::RasterStatus::Pending;
}
/// Create a Ready headless device whose surface has the given extent.
inline void CreateHeadlessGpu(Gpu& outGpu, uint32 width, uint32 height)
{
    rhi::DeviceDescription description;
    description.Required.PortableRaster = true;
    const rhi::DeviceStatus created =
        rhi::CreateDevice({}, { .Width = width, .Height = height }, description, outGpu.Device, outGpu.Surface);
    REQUIRE((created == rhi::DeviceStatus::Ready || created == rhi::DeviceStatus::Pending));
    outGpu.HasDevice = true;
    rhi::DeviceInfo info;
    const uint64 started = foundation::time::NowTicks();
    while (rhi::GetDeviceInfo(outGpu.Device, info) == rhi::DeviceStatus::Pending &&
           foundation::time::NowTicks() - started < TIMEOUT_NANOSECONDS)
    {
    }
    REQUIRE(rhi::GetDeviceInfo(outGpu.Device, info) == rhi::DeviceStatus::Ready);
}
/// Read a tightly packed RGBA8 image in bands that each fit one transfer slice.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): an image's width and height in pixels.
inline void ReadTexture(const Gpu& gpu, rhi::TextureHandle texture, uint32 width, uint32 height, uint8* outPixels)
{
    rhi::LifetimeCapabilities capabilities;
    REQUIRE(rhi::GetLifetimeCapabilities(gpu.Device, capabilities) == rhi::RasterStatus::Ready);
    const usize rowPitch = width * BYTES_PER_PIXEL;
    const usize stagingRow = (rowPitch + STAGING_ROW_ALIGNMENT - 1) / STAGING_ROW_ALIGNMENT * STAGING_ROW_ALIGNMENT;
    const uint32 rowsPerBand = static_cast<uint32>(capabilities.TransferBytes / stagingRow);
    REQUIRE(rowsPerBand > 0);
    for (uint32 row = 0; row < height; row += rowsPerBand)
    {
        const uint32 rows = row + rowsPerBand > height ? height - row : rowsPerBand;
        rhi::ReadbackTicket ticket;
        REQUIRE(rhi::RequestTextureReadback(gpu.Device,
                                            texture,
                                            { .Mip = 0, .X = 0, .Y = row, .Width = width, .Height = rows },
                                            rowPitch,
                                            ticket) == rhi::RasterStatus::Pending);
        REQUIRE(WaitFor(gpu, [&] { return rhi::GetStatus(gpu.Device, ticket); }) == rhi::RasterStatus::Ready);
        REQUIRE(rhi::CopyReadback(gpu.Device, ticket, outPixels + row * rowPitch, rows * rowPitch) ==
                rhi::RasterStatus::Ready);
        REQUIRE(rhi::Release(gpu.Device, ticket) == rhi::RasterStatus::Ready);
    }
}
} // namespace ludus::world_demo
