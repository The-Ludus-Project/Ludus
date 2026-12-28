#pragma once

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/math/geometry.hpp>

namespace ludus::graphics::renderer
{
struct ViewDescription;
struct SceneItem;
namespace internal
{
struct TerrainRange final
{
    foundation::usize Offset = 0;
    foundation::uint32 Count = 0;
    // Mesh metres on upload, world metres on a selected packet.
    foundation::float64 ErrorMetres = 0;
    foundation::float64 ErrorPixels = 0;
};

struct TerrainLevels final
{
    TerrainRange Middle;
    TerrainRange Far;
    foundation::uint32 Cells = 0;
};

// Only complete, regularly indexed XZ squares qualify. A non-grid or insufficient
// storage leaves the original draw intact. Each cut keeps the full boundary.
[[nodiscard]] TerrainLevels BuildTerrainLevels(foundation::BorrowedView<const foundation::math::Vector3> positions,
                                               foundation::BorrowedView<const foundation::uint32> indices,
                                               foundation::usize indexLimit,
                                               foundation::Array<foundation::uint32>& outIndices) noexcept;

[[nodiscard]] TerrainRange SelectTerrainRange(const TerrainLevels& levels,
                                              const foundation::math::Aabb3& boundsWorld,
                                              const SceneItem& item,
                                              const ViewDescription& view) noexcept;
} // namespace internal
} // namespace ludus::graphics::renderer
