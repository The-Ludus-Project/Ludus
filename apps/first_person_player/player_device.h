#pragma once

#include <ludus/graphics/renderer/render_graph.hpp>
#include <ludus/graphics/rhi/device.h>

namespace ludus::first_person
{
/// The built-in player's device: portable Raster with the engine's Raster World budgets, the same ones the
/// editor's World viewport admits, so a World the viewport draws also fits the player.
[[nodiscard]] inline graphics::rhi::DeviceDescription MakePlayerDeviceDescription() noexcept
{
    graphics::rhi::DeviceDescription description;
    description.Required.PortableRaster = true;
    description.Storage.ResourceBytes = graphics::renderer::RASTER_WORLD_RESOURCE_BYTES;
    description.Storage.HostBytes = graphics::renderer::RASTER_WORLD_HOST_BYTES;
    return description;
}
} // namespace ludus::first_person
