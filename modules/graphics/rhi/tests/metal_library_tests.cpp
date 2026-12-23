#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/threading/thread.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/foundation/time/timers.hpp>
#include <ludus/graphics/rhi/lifetime.h>
#include <ludus/graphics/rhi/raster.h>

#include "raster.h"

#include <catch2/catch_test_macros.hpp>

namespace
{
using namespace ludus::foundation;
namespace rhi = ludus::graphics::rhi;
namespace timing = ludus::foundation::time;

rhi::RasterStatus Settle(rhi::DeviceHandle device, rhi::RasterShaderHandle shader)
{
    timing::Deadline deadline;
    REQUIRE(deadline.Arm(timing::Now(), timing::Seconds(5)) == timing::TimeStatus::Ok);
    rhi::RasterStatus status = rhi::GetStatus(device, shader);
    while (status == rhi::RasterStatus::Pending && deadline.IsExpired(timing::Now()) == false)
    {
        threading::YieldThread();
        status = rhi::GetStatus(device, shader);
    }
    return status;
}
} // namespace

// A physical iPad loads the libraries that a Mac compiled for it; see docs/development/gpu-coverage-ledger.md.
// A Mac cannot load an iPadOS library, so this case covers the path choice and the visible failure.
TEST_CASE("Metal loads a supplied library and never falls back to its source", "[rhi][macos][gpu]")
{
    struct Guard final
    {
        ~Guard() noexcept
        {
            rhi::Shutdown();
        }
    } guard;
    rhi::Shutdown();
    rhi::DeviceHandle device;
    rhi::SurfaceHandle surface;
    rhi::StartupInfo failure;
    rhi::DeviceDescription description;
    description.Required.PortableRaster = true;
    const rhi::DeviceStatus started =
        rhi::CreateDevice({}, { .Width = 16, .Height = 16 }, description, device, surface, &failure);
    if (started != rhi::DeviceStatus::Ready && failure.Error == rhi::StartupError::AdapterUnavailable)
    {
        SKIP("[capability-unavailable:portable-raster] No Metal adapter on this host");
    }
    REQUIRE(started == rhi::DeviceStatus::Ready);

    rhi::RasterShaderDescription shader = ludus::shaders::raster::Fragment();
    rhi::RasterShaderHandle compiled;
    REQUIRE(rhi::CreateRasterShader(device, shader, compiled) != rhi::RasterStatus::InvalidDescription);
    CHECK(Settle(device, compiled) == rhi::RasterStatus::Ready);

    constexpr StaticArray<uint8, 8> NOT_A_LIBRARY{{'n', 'o', 't', ' ', 'M', 'T', 'L', 'B'}};
    shader.Artifact.MetalLibrary = {NOT_A_LIBRARY.GetData(), NOT_A_LIBRARY.GetSize()};
    rhi::RasterShaderHandle rejected;
    const rhi::RasterStatus created = rhi::CreateRasterShader(device, shader, rejected);
    CHECK(created != rhi::RasterStatus::Ready);
    CHECK((created == rhi::RasterStatus::Pending ? Settle(device, rejected) : created) == rhi::RasterStatus::Failed);

    // The library alone is a complete artifact; with neither, the description is rejected at once.
    shader.Artifact.Msl = {};
    rhi::RasterShaderHandle libraryOnly;
    CHECK(rhi::CreateRasterShader(device, shader, libraryOnly) != rhi::RasterStatus::InvalidDescription);
    shader.Artifact.MetalLibrary = {};
    rhi::RasterShaderHandle empty;
    CHECK(rhi::CreateRasterShader(device, shader, empty) == rhi::RasterStatus::InvalidDescription);
}
