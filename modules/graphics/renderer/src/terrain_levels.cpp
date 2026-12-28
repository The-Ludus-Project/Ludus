#include "internal/terrain_levels.h"
#include "internal/projected_error.h"

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/graphics/renderer/renderer.hpp>
#include <ludus/graphics/terrain/terrain_lod.h>

namespace ludus::graphics::renderer::internal
{
using namespace foundation;
namespace
{
constexpr uint32 INDICES_PER_CELL = 6;
constexpr usize SECOND_TRIANGLE = INDICES_PER_CELL / 2;
constexpr usize CANONICAL_SOUTH = SECOND_TRIANGLE + 1;
// Five four-cell blocks admit a full perimeter, a half-rate ring and a quarter-rate centre.
constexpr usize MIN_CELLS = 20;
constexpr uint32 FAR_STEP = 4;
constexpr uint32 MIDDLE_STEP = 2;

uint32 GetGridSize(BorrowedView<const math::Vector3> positions, BorrowedView<const uint32> indices) noexcept
{
    if (positions.GetSize() < (MIN_CELLS + 1) * (MIN_CELLS + 1) || indices.GetSize() < INDICES_PER_CELL)
    {
        return 0;
    }
    const bool isCanonical = indices[SECOND_TRIANGLE] == 0;
    const uint32 edge = isCanonical == true ? indices[CANONICAL_SOUTH] : indices[1];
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
    usize next = 0;
    for (uint32 row = 0; row < cells; ++row)
    {
        for (uint32 column = 0; column < cells; ++column)
        {
            const uint32 corner = row * edge + column;
            using Cell = StaticArray<uint32, INDICES_PER_CELL>;
            const uint32 south = corner + edge;
            const Cell pattern = isCanonical == true ? Cell{corner, south + 1, corner + 1, corner, south, south + 1}
                                                     : Cell{corner, south, corner + 1, corner + 1, south, south + 1};
            for (const uint32 index : pattern)
            {
                if (indices[next++] != index)
                {
                    return 0;
                }
            }
        }
    }
    return cells;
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
    if (indices.GetSize() >= indexLimit || outIndices.TryAddRange(indices) == false)
    {
        return {};
    }
    using terrain::TerrainGridDiagonal;
    const TerrainGridDiagonal diagonal =
        indices[SECOND_TRIANGLE] == 0 ? TerrainGridDiagonal::MinimumToMaximum : TerrainGridDiagonal::EastToSouth;
    const auto append = [&](uint32 stride) noexcept -> TerrainRange {
        const usize start = outIndices.GetSize();
        float64 error = 0;
        if (terrain::TryAppendTerrainGridCut(positions, cells, diagonal, stride, outIndices, indexLimit, error) !=
            terrain::TerrainRenderStatus::Success)
        {
            return {};
        }
        return {start * sizeof(uint32), static_cast<uint32>(outIndices.GetSize() - start), error};
    };
    const TerrainRange middle = append(MIDDLE_STEP);
    TerrainRange far = middle.Count == 0 ? TerrainRange{} : append(FAR_STEP);
    far.ErrorMetres = math::Max(middle.ErrorMetres, far.ErrorMetres);
    if (middle.Count == 0 || far.Count == 0)
    {
        outIndices.Clear();
        return {};
    }
    return {middle, far, cells};
}

TerrainRange SelectTerrainRange(const TerrainLevels& levels,
                                const math::Aabb3& boundsWorld,
                                const SceneItem& item,
                                const ViewDescription& view) noexcept
{
    if (levels.Cells == 0 || view.MaximumTerrainErrorMetres == 0)
    {
        return {};
    }
    const math::Vector3 low = boundsWorld.Min;
    const math::Vector3 high = boundsWorld.Max;
    const math::Vector3 cameraWorld = view.CameraPosition;
    const math::Vector3 closest{math::Clamp(cameraWorld.X, low.X, high.X),
                                math::Clamp(cameraWorld.Y, low.Y, high.Y),
                                math::Clamp(cameraWorld.Z, low.Z, high.Z)};
    const float32 distance = math::Length(cameraWorld - closest);
    const float32 spacing = math::Max(high.X - low.X, high.Z - low.Z) / static_cast<float32>(levels.Cells);
    // Keep more samples as viewport resolution grows. Distance is measured
    // from the nearest part of the tile so crossing its edge keeps both sides fine.
    constexpr float32 PIXELS_PER_SAMPLE = 4;
    const float32 threshold = spacing * static_cast<float32>(view.LodHeight) / PIXELS_PER_SAMPLE;
    if (view.OrthographicCamera == false && (threshold <= 0 || distance <= threshold))
    {
        return {};
    }
    const auto widen = [](math::Vector3 point) noexcept {
        return math::Vector3d{static_cast<float64>(point.X),
                              static_cast<float64>(point.Y),
                              static_cast<float64>(point.Z)};
    };
    float64 pixelsPerMetre = 0;
    if (TryGetPixelScale(widen(low), widen(high), view, pixelsPerMetre) == false)
    {
        return {};
    }
    const float64 scale = math::Length(widen(item.Transform.Columns[1]));
    constexpr float64 REFINE_PIXELS = 2;
    const float64 target =
        item.PreviousLod == true ? REFINE_PIXELS : REFINE_PIXELS * (1 - static_cast<float64>(view.LodHysteresis));
    const auto choose = [&](TerrainRange range) noexcept -> TerrainRange {
        range.ErrorMetres *= scale;
        range.ErrorPixels = range.ErrorMetres * pixelsPerMetre;
        return range.ErrorMetres <= view.MaximumTerrainErrorMetres && range.ErrorPixels <= target ? range
                                                                                                  : TerrainRange{};
    };
    if (view.OrthographicCamera == true || distance > 2 * threshold)
    {
        const TerrainRange far = choose(levels.Far);
        if (far.Count != 0)
        {
            return far;
        }
    }
    return choose(levels.Middle);
}
} // namespace ludus::graphics::renderer::internal
