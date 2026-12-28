#pragma once

#include "internal/readback.h"
#include "renderer_overlay.h"

#include <ludus/foundation/base/borrowed_view.hpp>
#include <ludus/foundation/base/types.h>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/threading/thread.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/graphics/renderer/overlays.hpp>
#include <ludus/graphics/rhi/device.h>
#include <ludus/graphics/rhi/graph.h>
#include <ludus/graphics/rhi/lifetime.h>

#include <catch2/catch_test_macros.hpp>

/// Headless surface and readback shared by the overlay pixel tests.
namespace ludus::renderer_tests
{
using namespace ludus::foundation;
namespace rr = ludus::graphics::renderer;
namespace rhi = ludus::graphics::rhi;
using Status = rhi::RasterStatus;
inline constexpr uint64 TIMEOUT_TICKS = 5 * time::NANOSECONDS_PER_SECOND;
inline constexpr uint32 EXTENT_PIXELS = 64;
inline constexpr uint32 MAX_SCALE = 2;
inline constexpr usize CHANNEL_COUNT = 4;
inline constexpr usize MAX_IMAGE_BYTES = usize{EXTENT_PIXELS} * EXTENT_PIXELS * MAX_SCALE * MAX_SCALE * CHANNEL_COUNT;
using Image = StaticArray<uint8, MAX_IMAGE_BYTES>;

/// A headless device, its square surface and an overlay renderer.
struct SurfaceFixture final
{
    rhi::DeviceHandle Device;
    rhi::SurfaceHandle Surface;
    rr::OverlayRenderer Overlays;

    ~SurfaceFixture()
    {
        Overlays.Reset();
        rhi::Shutdown();
    }

    void Start(uint32 extent)
    {
        rhi::Shutdown();
        rhi::DeviceDescription description;
        description.Required.PortableRaster = true;
        rhi::StartupInfo startup;
        const rhi::DeviceStatus started =
            rhi::CreateDevice({}, { .Width = extent, .Height = extent }, description, Device, Surface, &startup);
#if defined(LUDUS_TEST_METAL)
        if (started != rhi::DeviceStatus::Ready && startup.Error == rhi::StartupError::AdapterUnavailable)
        {
            SKIP("[capability-unavailable:portable-raster] No Metal adapter for overlay readback");
        }
#endif
        REQUIRE(started == rhi::DeviceStatus::Ready);
        const Status initialized = Overlays.Initialize(Device,
                                                       ludus::shaders::renderer_overlay::Vertex(),
                                                       ludus::shaders::renderer_overlay::Fragment());
        REQUIRE((initialized == Status::Ready || initialized == Status::Pending));
        Status setup = initialized;
        const uint64 startedAt = time::NowTicks();
        while (setup == Status::Pending && time::NowTicks() - startedAt < TIMEOUT_TICKS)
        {
            threading::YieldThread();
            setup = Overlays.Poll();
        }
        REQUIRE(setup == Status::Ready);
    }

    /// Draw the list over a black square surface and read its RGBA8 pixels.
    void
    Read(const rr::OverlayList& list, uint32 extent, Image& outImage, BorrowedView<const rr::OverlayPage> pages = {})
    {
        rr::PreparedOverlay overlay;
        Status status = Overlays.PreparePages(list, pages, overlay);
        REQUIRE((status == Status::Ready || status == Status::Pending));
        const uint64 startedAt = time::NowTicks();
        do
        {
            threading::YieldThread();
            REQUIRE(Overlays.Poll() == Status::Ready);
            status = Overlays.GetStatus(overlay);
        } while (status == Status::Pending && time::NowTicks() - startedAt < TIMEOUT_TICKS);
        REQUIRE(status == Status::Ready);
        REQUIRE(rhi::BeginFrame(Device, Surface) == rhi::DeviceStatus::Ready);
        rhi::RasterPassDescription pass;
        pass.ClearDepth = .5F;
        pass.DepthStore = rhi::RasterStore::Store;
        REQUIRE(rhi::BeginRasterPass(Device, pass) == Status::Ready);
        REQUIRE(Overlays.Draw(overlay, pass) == Status::Ready);
        rhi::SubmissionToken submission;
        REQUIRE(rhi::EndFrame(Device, submission) == Status::Ready);
        REQUIRE(rhi::backend::ReadHeadlessPixels({outImage.GetData(), usize{extent} * extent * CHANNEL_COUNT}));
        REQUIRE(Overlays.Release(overlay) == Status::Ready);
    }
};
} // namespace ludus::renderer_tests
