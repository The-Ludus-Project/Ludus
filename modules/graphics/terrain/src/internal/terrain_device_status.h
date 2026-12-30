#pragma once

// RHI status translation and handle helpers shared by the static terrain renderer's translation units.

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/graphics/rhi/raster.h>
#include <ludus/graphics/terrain/terrain_patch_mesh.h>

namespace ludus::graphics::terrain::internal
{
/// The device took ownership of the request; it is Ready now or a later poll completes it.
[[nodiscard]] LUDUS_INLINE bool IsAccepted(rhi::RasterStatus status) noexcept
{
    return status == rhi::RasterStatus::Ready || status == rhi::RasterStatus::Pending;
}

[[nodiscard]] TerrainRenderStatus ToTerrainStatus(rhi::RasterStatus status) noexcept;

/// Release a handle; a null handle is rejected as InvalidHandle and left unchanged, which is harmless here.
template <typename HandleType>
void DestroyHandle(rhi::DeviceHandle device, HandleType& inoutHandle) noexcept
{
    static_cast<void>(rhi::Destroy(device, inoutHandle));
    inoutHandle = {};
}

[[nodiscard]] LUDUS_INLINE foundation::BorrowedView<const foundation::uint8> GetBytes(const void* data,
                                                                                      foundation::usize size) noexcept
{
    return {static_cast<const foundation::uint8*>(data), size};
}
} // namespace ludus::graphics::terrain::internal
