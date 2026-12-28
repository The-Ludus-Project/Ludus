#pragma once

#include <ludus/foundation/base/types.h>

#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/containers/static_array.hpp>

#include <ludus/graphics/render_graph_cpu/raster.hpp>

namespace ludus::graphics::render_graph_cpu::internal
{
inline constexpr foundation::uint32 TRIANGLE_VERTEX_COUNT = 3;
inline constexpr foundation::uint32 CLIP_COMPONENT_COUNT = 4;
/// Clip planes: positive W, near, far and one guard plane per viewport side.
inline constexpr foundation::uint32 CLIP_PLANE_COUNT = 7;
/// A plane adds at most one vertex to a convex polygon.
inline constexpr foundation::uint32 MAX_SETUP_VERTICES = TRIANGLE_VERTEX_COUNT + CLIP_PLANE_COUNT;

/// Clip position that a vertex kernel returned.
using ClipPosition = foundation::StaticArray<foundation::float32, CLIP_COMPONENT_COUNT>;

/// Half-open pixel rectangle.
struct PixelBounds final
{
    foundation::int32 MinimumX = 0;
    foundation::int32 MinimumY = 0;
    foundation::int32 MaximumX = 0;
    foundation::int32 MaximumY = 0;
};

/// Vertex of a clipped triangle on the pixel grid. The attributes are linear in screen space.
struct SetupVertex final
{
    foundation::int32 X = 0;          ///< Column in 1/256 pixel.
    foundation::int32 Y = 0;          ///< Row in 1/256 pixel.
    foundation::float64 Depth = 0;    ///< Z over W, in [0, 1].
    foundation::float64 InverseW = 0; ///< One over clip W.
    /// Weights of the second and third original vertices, each over clip W.
    foundation::float64 SecondWeightOverW = 0;
    foundation::float64 ThirdWeightOverW = 0;
};

/// Clipped polygon of one triangle, drawn as a fan around its first vertex.
struct PrimitiveSetup final
{
    foundation::StaticArray<SetupVertex, MAX_SETUP_VERTICES> Vertices{};
    foundation::uint32 VertexCount = 0;
    foundation::int32 Orientation = 0; ///< Sign of the polygon's doubled area in pixel space, where Y points down.
    PixelBounds Bounds;                ///< Pixels whose center the polygon may cover, inside the viewport.
};

/// Outcome of preparing one triangle.
enum class SetupOutcome : foundation::uint8
{
    Ready,     ///< The setup may cover pixels.
    Empty,     ///< Clipping, culling or the pixel grid left nothing to draw.
    NonFinite, ///< A position component is not finite.
};

/// Clip one triangle, snap it to the 1/256 pixel grid and apply culling.
/// @param positions Clip positions in primitive order.
/// @param outSetup Prepared polygon; only valid when the result is Ready.
[[nodiscard]] SetupOutcome
PrepareTriangle(const foundation::StaticArray<ClipPosition, TRIANGLE_VERTEX_COUNT>& positions,
                const CpuRectangle& viewport,
                const CpuRasterState& state,
                PrimitiveSetup& outSetup) noexcept;

/// One covered pixel center and its screen-linear weights in one fan triangle.
struct CoveredSample final
{
    foundation::int32 X = 0;
    foundation::int32 Y = 0;
    foundation::uint32 Fan = 0;     ///< The fan triangle has polygon vertices 0, Fan + 1 and Fan + 2.
    foundation::float32 Depth = 0;  ///< Interpolated depth in [0, 1].
    foundation::float64 Second = 0; ///< Weight of vertex Fan + 1.
    foundation::float64 Third = 0;  ///< Weight of vertex Fan + 2.
};

/// Find the pixels of a rectangle that a prepared triangle covers, in row order.
/// @param samples Room for every pixel of the rectangle.
/// @return Written samples.
[[nodiscard]] foundation::uint32 CollectCoverage(const PrimitiveSetup& setup,
                                                 const PixelBounds& bounds,
                                                 foundation::BorrowedView<CoveredSample> samples) noexcept;

/// Perspective-correct weights of the original triangle at one sample.
struct PerspectiveWeights final
{
    foundation::float64 Second = 0;   ///< Weight of the second vertex; the first has one minus both.
    foundation::float64 Third = 0;    ///< Weight of the third vertex.
    foundation::float64 InverseW = 0; ///< Interpolated one over clip W.
};

[[nodiscard]] PerspectiveWeights GetPerspectiveWeights(const PrimitiveSetup& setup,
                                                       const CoveredSample& sample) noexcept;
} // namespace ludus::graphics::render_graph_cpu::internal
