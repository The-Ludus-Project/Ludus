#include "internal/terrain_levels.h"

#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>

namespace ludus::graphics::renderer::internal
{
using namespace foundation;
namespace
{
constexpr uint32 INDICES_PER_CELL = 6;
constexpr usize MIN_CELLS = 32;
constexpr uint32 FAR_STEP = 4;
constexpr uint32 MIDDLE_STEP = 2;

uint32 GetGridSize(BorrowedView<const math::Vector3> positions, BorrowedView<const uint32> indices) noexcept
{
    if (positions.GetSize() < (MIN_CELLS + 1) * (MIN_CELLS + 1) || indices.GetSize() < INDICES_PER_CELL)
    {
        return 0;
    }
    const uint32 edge = indices[1];
    // Indices have already been range checked. Bound the products before computing them.
    if (edge <= MIN_CELLS || edge > positions.GetSize() / edge ||
        static_cast<usize>(edge) * edge != positions.GetSize())
    {
        return 0;
    }
    const uint32 cells = edge - 1;
    if (cells % FAR_STEP != 0 || indices.GetSize() % INDICES_PER_CELL != 0 ||
        indices.GetSize() / INDICES_PER_CELL != static_cast<usize>(cells) * cells)
    {
        return 0;
    }
    const math::Vector3 first = positions[0];
    const float32 spacing = positions[1].X - first.X;
    if (spacing <= 0)
    {
        return 0;
    }
    usize next = 0;
    for (uint32 row = 0; row < edge; ++row)
    {
        for (uint32 column = 0; column < edge; ++column)
        {
            const uint32 corner = row * edge + column;
            const math::Vector3 point = positions[corner];
            if (point.X != first.X + static_cast<float32>(column) * spacing ||
                point.Z != first.Z + static_cast<float32>(row) * spacing)
            {
                return 0;
            }
            if (row < cells && column < cells)
            {
                const uint32 pattern[]{corner, corner + edge, corner + 1, corner + 1, corner + edge, corner + edge + 1};
                for (const uint32 index : pattern)
                {
                    if (indices[next++] != index)
                    {
                        return 0;
                    }
                }
            }
        }
    }
    return cells;
}

TerrainRange AppendLevel(uint32 cells, uint32 step, Array<uint32>& inoutIndices) noexcept
{
    const usize start = inoutIndices.GetSize();
    const uint32 edge = cells + 1;
    const auto append = [&](uint32 a, uint32 b, uint32 c) noexcept {
        const uint32 triangle[]{a, b, c};
        return inoutIndices.TryAddRange(triangle);
    };
    for (uint32 z = 0; z < cells; z += step)
    {
        for (uint32 x = 0; x < cells; x += step)
        {
            const uint32 first = z * edge + x;
            const uint32 last = first + step * (edge + 1);
            if (x != 0 && z != 0 && x + step != cells && z + step != cells)
            {
                if (append(first, first + step * edge, first + step) == false ||
                    append(first + step, first + step * edge, last) == false)
                {
                    return {};
                }
                continue;
            }
            // Fan a border cell from its measured centre. Only outside edges
            // use unit segments. Interior edges still match the coarse grid.
            const uint32 center = first + (last - first) / 2;
            const auto connect = [&](uint32 corner, uint32 delta, bool isBoundary, bool isReversed) noexcept {
                const uint32 stride = isBoundary == true ? 1 : step;
                for (uint32 i = 0; i < step; i += stride)
                {
                    const uint32 a = corner + i * delta;
                    const uint32 b = a + stride * delta;
                    if (append(center, isReversed == true ? b : a, isReversed == true ? a : b) == false)
                    {
                        return false;
                    }
                }
                return true;
            };
            if (connect(first, edge, x == 0, false) == false ||
                connect(first + step * edge, 1, z + step == cells, false) == false ||
                connect(first + step, edge, x + step == cells, true) == false ||
                connect(first, 1, z == 0, true) == false)
            {
                return {};
            }
        }
    }
    return {start * sizeof(uint32), static_cast<uint32>(inoutIndices.GetSize() - start)};
}
} // namespace

TerrainLevels BuildTerrainLevels(BorrowedView<const math::Vector3> positions,
                                 BorrowedView<const uint32> indices,
                                 usize indexLimit,
                                 Array<uint32>& outIndices) noexcept
{
    outIndices.Clear();
    const uint32 cells = GetGridSize(positions, indices);
    if (cells == 0)
    {
        return {};
    }
    // Each coarse cell adds two triangles, a border cell adds two more,
    // and each unit subdivision on its outer edge adds one.
    constexpr usize SIDES = 4;
    constexpr usize CORNERS = 3;
    const auto count = [cells](usize step) noexcept {
        const usize side = cells / step;
        return CORNERS * (2 * side * side + 2 * SIDES * (side - 1) + SIDES * side * (step - 1));
    };
    const usize extra = count(MIDDLE_STEP) + count(FAR_STEP);
    if (indices.GetSize() > indexLimit || extra > indexLimit - indices.GetSize() ||
        outIndices.TryEnsureCapacity(indices.GetSize() + extra) == false || outIndices.TryAddRange(indices) == false)
    {
        return {};
    }
    const TerrainRange middle = AppendLevel(cells, MIDDLE_STEP, outIndices);
    const TerrainRange far = AppendLevel(cells, FAR_STEP, outIndices);
    if (middle.Count == 0 || far.Count == 0)
    {
        outIndices.Clear();
        return {};
    }
    return {middle, far, cells};
}

TerrainRange SelectTerrainRange(const TerrainLevels& levels,
                                const math::Aabb3& boundsWorld,
                                math::Vector3 cameraWorld,
                                uint32 heightPixels) noexcept
{
    if (levels.Cells == 0)
    {
        return {};
    }
    const math::Vector3 low = boundsWorld.Min;
    const math::Vector3 high = boundsWorld.Max;
    const math::Vector3 closest{math::Clamp(cameraWorld.X, low.X, high.X),
                                math::Clamp(cameraWorld.Y, low.Y, high.Y),
                                math::Clamp(cameraWorld.Z, low.Z, high.Z)};
    const float32 distance = math::Length(cameraWorld - closest);
    const float32 spacing = math::Max(high.X - low.X, high.Z - low.Z) / static_cast<float32>(levels.Cells);
    // Keep more samples as viewport resolution grows. Distance is measured
    // from the nearest part of the tile so crossing its edge keeps both sides fine.
    constexpr float32 PIXELS_PER_SAMPLE = 4;
    const float32 threshold = spacing * static_cast<float32>(heightPixels) / PIXELS_PER_SAMPLE;
    if (threshold > 0 && distance > threshold)
    {
        return distance > 2 * threshold ? levels.Far : levels.Middle;
    }
    return {};
}
} // namespace ludus::graphics::renderer::internal
