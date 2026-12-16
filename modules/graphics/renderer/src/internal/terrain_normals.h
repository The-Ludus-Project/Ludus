#pragma once

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/graphics/rhi/raster.h>

namespace ludus::graphics::renderer::internal
{
struct Vertex final
{
    foundation::math::Vector3 Position;
    foundation::math::Vector2 Uv;
    foundation::math::Vector3 Normal;
    foundation::math::Vector2 BakeUv;
    foundation::math::Vector4 Tangent;
    foundation::math::Vector4 Color;
    foundation::math::Vector2 MaterialUv1;
};

/// For a validated upward height surface, isolate only corners facing into their triangle.
/// Empty output indices retain the source stream. A failure discards the entire pending upload.
[[nodiscard]] rhi::RasterStatus RepairTerrainNormals(foundation::BorrowedView<const foundation::uint32> indices,
                                                     foundation::usize vertexLimit,
                                                     foundation::Array<Vertex>& inoutVertices,
                                                     foundation::Array<foundation::uint32>& outIndices) noexcept;
} // namespace ludus::graphics::renderer::internal
