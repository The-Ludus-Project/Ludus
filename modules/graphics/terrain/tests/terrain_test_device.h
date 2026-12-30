#pragma once

#include "terrain_static_scenes.h"
#include <catch2/catch_test_macros.hpp>
#include <ludus/graphics/rhi/device.h>

namespace ludus::graphics::terrain::testing
{
struct DeviceOwner final
{
    rhi::DeviceHandle Device;
    rhi::SurfaceHandle Surface;
    bool IsReady = false;

    DeviceOwner()
    {
        rhi::Shutdown();
        rhi::DeviceDescription description;
        description.Required.PortableRaster = true;
        description.EnableGpuTiming = true;
        rhi::StartupInfo failure;
        const rhi::DeviceStatus status = rhi::CreateDevice({},
                                                           { .Width = SCENE_WIDTH, .Height = SCENE_HEIGHT },
                                                           description,
                                                           Device,
                                                           Surface,
                                                           &failure);
        if (status != rhi::DeviceStatus::Ready && failure.Error == rhi::StartupError::AdapterUnavailable)
        {
            return;
        }
        REQUIRE(status == rhi::DeviceStatus::Ready);
        IsReady = true;
    }
    ~DeviceOwner()
    {
        rhi::Shutdown();
    }
    DeviceOwner(const DeviceOwner&) = delete;
    DeviceOwner& operator=(const DeviceOwner&) = delete;
};

/// Skip with the ledger capability tag when the host exposes no adapter with the portable raster profile.
#define REQUIRE_PORTABLE_RASTER(owner)                                                                                 \
    do                                                                                                                 \
    {                                                                                                                  \
        if ((owner).IsReady == false)                                                                                  \
        {                                                                                                              \
            SKIP("[capability-unavailable:portable-raster] no adapter with the portable raster profile");              \
        }                                                                                                              \
    } while (false)

} // namespace ludus::graphics::terrain::testing
