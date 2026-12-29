#include "triangle_setup.hpp"

#include <ludus/foundation/base/core.h>
#include <ludus/foundation/math/scalar.hpp>

// Thanks to Ivan E. Sutherland and Gary W. Hodgman, "Reentrant Polygon Clipping", Communications of the ACM 17(1),
// 1974, pages 32-42, https://doi.org/10.1145/360767.360802, for clipping a convex polygon against one plane at a
// time. Thanks to James F. Blinn and Martin E. Newell, "Clipping Using Homogeneous Coordinates", SIGGRAPH 1978, pages
// 245-251, https://doi.org/10.1145/800248.807398, for doing so before the division by W.
//
// Thanks to Juan Pineda, "A Parallel Algorithm for Polygon Rasterization", SIGGRAPH 1988, pages 17-20,
// https://doi.org/10.1145/54852.378457, for the edge functions that CollectCoverage steps over a tile. Thanks to
// Fabian Giesen, "The barycentric conspiracy" and "Triangle rasterization in practice", 2013,
// https://fgiesen.wordpress.com/2013/02/08/triangle-rasterization-in-practice/, for the fixed-point grid and the
// integer top-left bias. The top-left rule itself follows Microsoft, "Direct3D 11.3 Functional Specification",
// section 3.4.2, https://microsoft.github.io/DirectX-Specs/d3d/archive/D3D11_3_FunctionalSpec.htm.
//
// Thanks to Jim Blinn, "Hyperbolic Interpolation", IEEE Computer Graphics and Applications 12(4), 1992, pages 89-94,
// https://doi.org/10.1109/38.144833, for interpolating attributes over W together with one over W.
//
// Ludus departs from these sources by counting the signed coverage of a fan. Snapping can make a clipped polygon
// slightly concave, and the signed count still covers each pixel of its outline exactly once.

namespace ludus::graphics::render_graph_cpu::internal
{
using foundation::BorrowedView;
using foundation::float32;
using foundation::float64;
using foundation::int32;
using foundation::int64;
using foundation::StaticArray;
using foundation::uint32;

namespace
{
/// Subpixel positions per pixel, as on current GPUs.
constexpr int32 SUBPIXEL_COUNT = 256;
constexpr int32 SUBPIXEL_SHIFT = 8;
constexpr int32 PIXEL_CENTER = SUBPIXEL_COUNT / 2;
/// Distance in pixels from the viewport center to the guard planes. Together with MAX_CPU_TEXTURE_EXTENT it keeps a
/// grid coordinate below 2^24, so a doubled area stays below 2^51 and converts to binary64 exactly.
constexpr float64 GUARD_PIXELS = 32768;
/// Smallest accepted clip W. It only keeps the division finite: the guard planes bound the quotient.
constexpr float64 MINIMUM_CLIP_W = 1.0e-30;

/// Polygon vertex during clipping.
struct ClipVertex final
{
    StaticArray<float64, CLIP_COMPONENT_COUNT> Position{}; ///< Clip X, Y, Z and W.
    float64 SecondWeight = 0;                              ///< Weight of the second original vertex.
    float64 ThirdWeight = 0;                               ///< Weight of the third original vertex.
};

struct ClipPolygon final
{
    StaticArray<ClipVertex, MAX_SETUP_VERTICES> Vertices{};
    uint32 VertexCount = 0;
};

/// Guard plane slopes: the largest absolute clip X and Y per unit of W.
struct GuardBand final
{
    float64 X = 0;
    float64 Y = 0;
};

/// Signed distance to one clip plane, scaled by W. Zero lies inside.
[[nodiscard]] float64 GetPlaneDistance(uint32 plane,
                                       const StaticArray<float64, CLIP_COMPONENT_COUNT>& position,
                                       const GuardBand& guard) noexcept
{
    const float64 x = position[0];
    const float64 y = position[1];
    const float64 z = position[2];
    const float64 w = position[CLIP_COMPONENT_COUNT - 1];
    constexpr uint32 NEAR_PLANE = 1;
    constexpr uint32 FAR_PLANE = 2;
    constexpr uint32 LEFT_PLANE = 3;
    constexpr uint32 RIGHT_PLANE = 4;
    constexpr uint32 BOTTOM_PLANE = 5;
    switch (plane)
    {
        case 0:
            return w - MINIMUM_CLIP_W;
        case NEAR_PLANE:
            return z;
        case FAR_PLANE:
            return w - z;
        case LEFT_PLANE:
            return guard.X * w + x;
        case RIGHT_PLANE:
            return guard.X * w - x;
        case BOTTOM_PLANE:
            return guard.Y * w + y;
        default:
            return guard.Y * w - y;
    }
}

/// Intersect an edge with a plane. The result starts from the inside vertex, so both triangles of a shared edge
/// compute the same point whichever way they traverse it.
[[nodiscard]] ClipVertex
Intersect(const ClipVertex& inside, const ClipVertex& outside, float64 insideDistance, float64 outsideDistance) noexcept
{
    const float64 fraction = insideDistance / (insideDistance - outsideDistance);
    ClipVertex result;
    for (uint32 component = 0; component < CLIP_COMPONENT_COUNT; ++component)
    {
        result.Position[component] =
            inside.Position[component] + fraction * (outside.Position[component] - inside.Position[component]);
    }
    result.SecondWeight = inside.SecondWeight + fraction * (outside.SecondWeight - inside.SecondWeight);
    result.ThirdWeight = inside.ThirdWeight + fraction * (outside.ThirdWeight - inside.ThirdWeight);
    return result;
}

void ClipToPlane(uint32 plane, const GuardBand& guard, ClipPolygon& inoutPolygon) noexcept
{
    ClipPolygon result;
    for (uint32 index = 0; index < inoutPolygon.VertexCount; ++index)
    {
        const ClipVertex& current = inoutPolygon.Vertices[index];
        const ClipVertex& next = inoutPolygon.Vertices[(index + 1) % inoutPolygon.VertexCount];
        const float64 currentDistance = GetPlaneDistance(plane, current.Position, guard);
        const float64 nextDistance = GetPlaneDistance(plane, next.Position, guard);
        const bool isCurrentInside = currentDistance >= 0;
        const bool isNextInside = nextDistance >= 0;
        // Rounding could place a clipped vertex outside a plane again and add a vertex per plane at most.
        if (isCurrentInside == true && result.VertexCount < MAX_SETUP_VERTICES)
        {
            result.Vertices[result.VertexCount++] = current;
        }
        if (isCurrentInside != isNextInside && result.VertexCount < MAX_SETUP_VERTICES)
        {
            result.Vertices[result.VertexCount++] = isCurrentInside == true
                                                        ? Intersect(current, next, currentDistance, nextDistance)
                                                        : Intersect(next, current, nextDistance, currentDistance);
        }
    }
    inoutPolygon = result;
}

/// Load a triangle and clip it. An empty polygon has no vertices.
void ClipTriangle(const StaticArray<ClipPosition, TRIANGLE_VERTEX_COUNT>& positions,
                  const GuardBand& guard,
                  ClipPolygon& outPolygon) noexcept
{
    ClipPolygon polygon;
    polygon.VertexCount = TRIANGLE_VERTEX_COUNT;
    for (uint32 vertex = 0; vertex < TRIANGLE_VERTEX_COUNT; ++vertex)
    {
        for (uint32 component = 0; component < CLIP_COMPONENT_COUNT; ++component)
        {
            polygon.Vertices[vertex].Position[component] = static_cast<float64>(positions[vertex][component]);
        }
    }
    polygon.Vertices[1].SecondWeight = 1;
    polygon.Vertices[2].ThirdWeight = 1;
    for (uint32 plane = 0; plane < CLIP_PLANE_COUNT && polygon.VertexCount != 0; ++plane)
    {
        uint32 outsideCount = 0;
        for (uint32 vertex = 0; vertex < polygon.VertexCount; ++vertex)
        {
            outsideCount += GetPlaneDistance(plane, polygon.Vertices[vertex].Position, guard) >= 0 ? 0U : 1U;
        }
        if (outsideCount == polygon.VertexCount)
        {
            polygon.VertexCount = 0;
        }
        else if (outsideCount != 0)
        {
            ClipToPlane(plane, guard, polygon);
        }
    }
    outPolygon = polygon;
}

[[nodiscard]] int32 SnapToGrid(float64 pixel) noexcept
{
    return static_cast<int32>(foundation::math::Floor(pixel * SUBPIXEL_COUNT + 0.5));
}

/// Divide by W and map to the pixel grid. The clamps repeat the clip bounds, because rounding can leave a clipped
/// vertex slightly outside a plane and an unbounded quotient near W zero.
[[nodiscard]] SetupVertex
ProjectVertex(const ClipVertex& vertex, const CpuRectangle& viewport, const GuardBand& guard) noexcept
{
    const float64 inverseW = 1.0 / foundation::math::Max(vertex.Position[CLIP_COMPONENT_COUNT - 1], MINIMUM_CLIP_W);
    const float64 x = foundation::math::Clamp(vertex.Position[0] * inverseW, -guard.X, guard.X);
    const float64 y = foundation::math::Clamp(vertex.Position[1] * inverseW, -guard.Y, guard.Y);
    const float64 column = (x * 0.5 + 0.5) * viewport.Width + viewport.X;
    const float64 row = (0.5 - y * 0.5) * viewport.Height + viewport.Y;
    return
    {
        .X = SnapToGrid(column),
        .Y = SnapToGrid(row),
        .Depth = foundation::math::Clamp(vertex.Position[2] * inverseW, 0.0, 1.0),
        .InverseW = inverseW,
        .SecondWeightOverW = vertex.SecondWeight * inverseW,
        .ThirdWeightOverW = vertex.ThirdWeight * inverseW,
    };
}

/// Doubled signed area of a grid triangle. It is positive when the vertices turn clockwise on screen.
[[nodiscard]] int64 GetDoubledArea(const SetupVertex& a, const SetupVertex& b, const SetupVertex& c) noexcept
{
    return (int64{b.X} - a.X) * (int64{c.Y} - a.Y) - (int64{b.Y} - a.Y) * (int64{c.X} - a.X);
}

[[nodiscard]] int32 GetSign(int64 value) noexcept
{
    return (value > 0 ? 1 : 0) - (value < 0 ? 1 : 0);
}

[[nodiscard]] bool IsCulled(int32 orientation, const CpuRasterState& state) noexcept
{
    // Counterclockwise with Y up is counterclockwise on screen, where the doubled area is negative.
    const bool isCounterClockwise = orientation < 0;
    const bool isFront = isCounterClockwise == (state.Front == CpuFrontFace::CounterClockwise);
    return (state.Cull == CpuCullMode::Back && isFront == false) ||
           (state.Cull == CpuCullMode::Front && isFront == true);
}

/// Bound the pixels whose centers lie between the polygon's extremes.
[[nodiscard]] PixelBounds GetPolygonBounds(const PrimitiveSetup& setup, const CpuRectangle& viewport) noexcept
{
    int32 minimumX = setup.Vertices[0].X;
    int32 minimumY = setup.Vertices[0].Y;
    int32 maximumX = minimumX;
    int32 maximumY = minimumY;
    for (uint32 index = 1; index < setup.VertexCount; ++index)
    {
        const SetupVertex& vertex = setup.Vertices[index];
        minimumX = foundation::math::Min(minimumX, vertex.X);
        minimumY = foundation::math::Min(minimumY, vertex.Y);
        maximumX = foundation::math::Max(maximumX, vertex.X);
        maximumY = foundation::math::Max(maximumY, vertex.Y);
    }
    // Shifting a signed value right rounds toward negative infinity.
    constexpr int32 ROUND_UP = SUBPIXEL_COUNT - 1 - PIXEL_CENTER;
    const PixelBounds polygon
    {
        .MinimumX = (minimumX + ROUND_UP) >> SUBPIXEL_SHIFT,
        .MinimumY = (minimumY + ROUND_UP) >> SUBPIXEL_SHIFT,
        .MaximumX = ((maximumX - PIXEL_CENTER) >> SUBPIXEL_SHIFT) + 1,
        .MaximumY = ((maximumY - PIXEL_CENTER) >> SUBPIXEL_SHIFT) + 1,
    };
    const PixelBounds target
    {
        .MinimumX = static_cast<int32>(viewport.X),
        .MinimumY = static_cast<int32>(viewport.Y),
        .MaximumX = static_cast<int32>(viewport.X + viewport.Width),
        .MaximumY = static_cast<int32>(viewport.Y + viewport.Height),
    };
    return
    {
        .MinimumX = foundation::math::Max(polygon.MinimumX, target.MinimumX),
        .MinimumY = foundation::math::Max(polygon.MinimumY, target.MinimumY),
        .MaximumX = foundation::math::Min(polygon.MaximumX, target.MaximumX),
        .MaximumY = foundation::math::Min(polygon.MaximumY, target.MaximumY),
    };
}

/// Edge function of one directed edge, positive on the inside.
struct EdgeFunction final
{
    int64 Row = 0;     ///< Value at the first pixel center of the current row.
    int64 Value = 0;   ///< Value at the current pixel center.
    int64 StepX = 0;   ///< Change per pixel to the right.
    int64 StepY = 0;   ///< Change per pixel down.
    int64 Minimum = 1; ///< Smallest covered value: zero for a top or left edge.
};

[[nodiscard]] EdgeFunction
MakeEdge(const SetupVertex& start, const SetupVertex& end, int32 orientation, const PixelBounds& bounds) noexcept
{
    const int64 deltaX = (int64{end.X} - start.X) * orientation;
    const int64 deltaY = (int64{end.Y} - start.Y) * orientation;
    const int64 sampleX = int64{bounds.MinimumX} * SUBPIXEL_COUNT + PIXEL_CENTER;
    const int64 sampleY = int64{bounds.MinimumY} * SUBPIXEL_COUNT + PIXEL_CENTER;
    // With the inside on the positive side, a left edge runs up and a top edge runs right.
    const bool isTopLeft = deltaY < 0 || (deltaY == 0 && deltaX > 0);
    const int64 value = deltaX * (sampleY - start.Y) - deltaY * (sampleX - start.X);
    return
    {
        .Row = value,
        .Value = value,
        .StepX = -deltaY * SUBPIXEL_COUNT,
        .StepY = deltaX * SUBPIXEL_COUNT,
        .Minimum = isTopLeft == true ? 0 : 1,
    };
}

/// One nondegenerate triangle of a polygon fan.
struct FanTriangle final
{
    /// Edges opposite the fan's first, second and third vertex.
    StaticArray<EdgeFunction, TRIANGLE_VERTEX_COUNT> Edges{};
    float64 InverseArea = 0;
    uint32 Fan = 0;
    int32 Orientation = 0;
};

using FanArray = StaticArray<FanTriangle, MAX_SETUP_VERTICES - 2>;

[[nodiscard]] uint32 MakeFan(const PrimitiveSetup& setup, const PixelBounds& bounds, FanArray& outFan) noexcept
{
    uint32 count = 0;
    const SetupVertex& first = setup.Vertices[0];
    for (uint32 fan = 0; fan + 2 < setup.VertexCount; ++fan)
    {
        const SetupVertex& second = setup.Vertices[fan + 1];
        const SetupVertex& third = setup.Vertices[fan + 2];
        const int64 area = GetDoubledArea(first, second, third);
        const int32 orientation = GetSign(area);
        if (orientation == 0)
        {
            continue;
        }
        FanTriangle& triangle = outFan[count++];
        triangle.Edges[0] = MakeEdge(second, third, orientation, bounds);
        triangle.Edges[1] = MakeEdge(third, first, orientation, bounds);
        triangle.Edges[2] = MakeEdge(first, second, orientation, bounds);
        triangle.InverseArea = 1.0 / static_cast<float64>(area * orientation);
        triangle.Fan = fan;
        triangle.Orientation = orientation;
    }
    return count;
}

[[nodiscard]] bool IsInside(const FanTriangle& triangle) noexcept
{
    return triangle.Edges[0].Value >= triangle.Edges[0].Minimum &&
           triangle.Edges[1].Value >= triangle.Edges[1].Minimum && triangle.Edges[2].Value >= triangle.Edges[2].Minimum;
}

/// Interpolate a screen-linear quantity from its values at the fan triangle's vertices.
[[nodiscard]] float64
InterpolateLinear(float64 first, float64 second, float64 third, const CoveredSample& sample) noexcept
{
    return first + sample.Second * (second - first) + sample.Third * (third - first);
}
} // namespace

SetupOutcome PrepareTriangle(const StaticArray<ClipPosition, TRIANGLE_VERTEX_COUNT>& positions,
                             const CpuRectangle& viewport,
                             const CpuRasterState& state,
                             PrimitiveSetup& outSetup) noexcept
{
    for (const ClipPosition& position : positions)
    {
        for (const float32 component : position)
        {
            if (foundation::math::IsFinite(component) == false)
            {
                return SetupOutcome::NonFinite;
            }
        }
    }
    const GuardBand guard{ .X = 2.0 * GUARD_PIXELS / viewport.Width, .Y = 2.0 * GUARD_PIXELS / viewport.Height };
    ClipPolygon polygon;
    ClipTriangle(positions, guard, polygon);
    if (polygon.VertexCount < TRIANGLE_VERTEX_COUNT)
    {
        return SetupOutcome::Empty;
    }
    PrimitiveSetup setup;
    setup.VertexCount = polygon.VertexCount;
    int64 area = 0;
    for (uint32 index = 0; index < polygon.VertexCount; ++index)
    {
        setup.Vertices[index] = ProjectVertex(polygon.Vertices[index], viewport, guard);
        if (index >= 2)
        {
            area += GetDoubledArea(setup.Vertices[0], setup.Vertices[index - 1], setup.Vertices[index]);
        }
    }
    setup.Orientation = GetSign(area);
    if (setup.Orientation == 0 || IsCulled(setup.Orientation, state) == true)
    {
        return SetupOutcome::Empty;
    }
    setup.Bounds = GetPolygonBounds(setup, viewport);
    if (setup.Bounds.MinimumX >= setup.Bounds.MaximumX || setup.Bounds.MinimumY >= setup.Bounds.MaximumY)
    {
        return SetupOutcome::Empty;
    }
    outSetup = setup;
    return SetupOutcome::Ready;
}

uint32
CollectCoverage(const PrimitiveSetup& setup, const PixelBounds& bounds, BorrowedView<CoveredSample> samples) noexcept
{
    const PixelBounds covered
    {
        .MinimumX = foundation::math::Max(setup.Bounds.MinimumX, bounds.MinimumX),
        .MinimumY = foundation::math::Max(setup.Bounds.MinimumY, bounds.MinimumY),
        .MaximumX = foundation::math::Min(setup.Bounds.MaximumX, bounds.MaximumX),
        .MaximumY = foundation::math::Min(setup.Bounds.MaximumY, bounds.MaximumY),
    };
    FanArray fan{};
    const uint32 fanCount = MakeFan(setup, covered, fan);
    uint32 sampleCount = 0;
    for (int32 y = covered.MinimumY; y < covered.MaximumY; ++y)
    {
        for (int32 x = covered.MinimumX; x < covered.MaximumX; ++x)
        {
            int32 winding = 0;
            const FanTriangle* containingOrNull = nullptr;
            for (uint32 index = 0; index < fanCount; ++index)
            {
                FanTriangle& triangle = fan[index];
                if (IsInside(triangle) == true)
                {
                    winding += triangle.Orientation;
                    containingOrNull = triangle.Orientation == setup.Orientation ? &triangle : containingOrNull;
                }
            }
            if (winding * setup.Orientation > 0 && containingOrNull != nullptr)
            {
                CoveredSample& sample = samples[sampleCount++];
                sample.X = x;
                sample.Y = y;
                sample.Fan = containingOrNull->Fan;
                sample.Second = static_cast<float64>(containingOrNull->Edges[1].Value) * containingOrNull->InverseArea;
                sample.Third = static_cast<float64>(containingOrNull->Edges[2].Value) * containingOrNull->InverseArea;
                const float64 depth = InterpolateLinear(setup.Vertices[0].Depth,
                                                        setup.Vertices[sample.Fan + 1].Depth,
                                                        setup.Vertices[sample.Fan + 2].Depth,
                                                        sample);
                sample.Depth = static_cast<float32>(foundation::math::Clamp(depth, 0.0, 1.0));
            }
            for (uint32 index = 0; index < fanCount; ++index)
            {
                for (EdgeFunction& edge : fan[index].Edges)
                {
                    edge.Value += edge.StepX;
                }
            }
        }
        for (uint32 index = 0; index < fanCount; ++index)
        {
            for (EdgeFunction& edge : fan[index].Edges)
            {
                edge.Row += edge.StepY;
                edge.Value = edge.Row;
            }
        }
    }
    return sampleCount;
}

PerspectiveWeights GetPerspectiveWeights(const PrimitiveSetup& setup, const CoveredSample& sample) noexcept
{
    const SetupVertex& first = setup.Vertices[0];
    const SetupVertex& second = setup.Vertices[sample.Fan + 1];
    const SetupVertex& third = setup.Vertices[sample.Fan + 2];
    const float64 inverseW = InterpolateLinear(first.InverseW, second.InverseW, third.InverseW, sample);
    const float64 secondWeight =
        InterpolateLinear(first.SecondWeightOverW, second.SecondWeightOverW, third.SecondWeightOverW, sample);
    const float64 thirdWeight =
        InterpolateLinear(first.ThirdWeightOverW, second.ThirdWeightOverW, third.ThirdWeightOverW, sample);
    return { .Second = secondWeight / inverseW, .Third = thirdWeight / inverseW, .InverseW = inverseW };
}
} // namespace ludus::graphics::render_graph_cpu::internal
