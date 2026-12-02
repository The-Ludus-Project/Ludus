#include "player_device.h"

#include <ludus/graphics/renderer/render_graph.hpp>

#include <catch2/catch_test_macros.hpp>

using namespace ludus;

TEST_CASE("The built-in player admits the engine's Raster World budgets, like the World viewport", "[first-person]")
{
    const graphics::rhi::DeviceDescription description = first_person::MakePlayerDeviceDescription();
    CHECK(description.Required.PortableRaster == true);
    CHECK(description.Storage.ResourceBytes == graphics::renderer::RASTER_WORLD_RESOURCE_BYTES);
    CHECK(description.Storage.HostBytes == graphics::renderer::RASTER_WORLD_HOST_BYTES);
    // The RHI defaults are too small for a large imported World such as Sponza.
    const graphics::rhi::DeviceDescription defaults;
    CHECK(description.Storage.ResourceBytes > defaults.Storage.ResourceBytes);
    CHECK(description.Storage.HostBytes > defaults.Storage.HostBytes);
}
