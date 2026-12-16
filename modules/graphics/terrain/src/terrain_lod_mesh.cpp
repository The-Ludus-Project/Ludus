#include <ludus/graphics/terrain/terrain_lod.h>

#include <ludus/foundation/base/checked_integer.hpp>
#include <ludus/foundation/math/queries.hpp>
#include <ludus/foundation/math/scalar.hpp>

namespace ludus::graphics::terrain
{
using namespace foundation;
namespace
{
constexpr usize TRIANGLE_CORNERS = 3;

constexpr uint32 HALF_STEPS = 2;
// At most half one binary32 ulp after conversion to anchor-relative Y, plus an outward
// allowance for the recorded binary32 codec bound and the double-precision plane arithmetic.
constexpr float64 FLOAT_ROUNDING = 0x1p-23;
constexpr float64 OVERLAY_ROUNDING_METRES = 0x1p-30;

struct Sample final
{
    uint32 X = 0;
    uint32 Z = 0;
};

[[nodiscard]] uint32 GetIndex(Sample point, uint32 cells) noexcept
{
    return point.Z * (cells + 1) + point.X;
}

// Collapse both incident edges before emitting a corner triangle. Dropping repeated
// indices leaves a single connected fan, including at all four doubly stitched corners.
[[nodiscard]] Sample GetRetained(Sample point, uint32 cells, uint32 stride, uint32 mask) noexcept
{
    if (((point.Z == 0 && (mask & TERRAIN_STITCH_NORTH) != 0) ||
         (point.Z == cells && (mask & TERRAIN_STITCH_SOUTH) != 0)) &&
        (point.X & stride) != 0)
    {
        point.X -= stride;
    }
    if (((point.X == 0 && (mask & TERRAIN_STITCH_WEST) != 0) ||
         (point.X == cells && (mask & TERRAIN_STITCH_EAST) != 0)) &&
        (point.Z & stride) != 0)
    {
        point.Z -= stride;
    }
    return point;
}

template <typename Visitor>
[[nodiscard]] bool VisitCell(Sample point, uint32 cells, uint32 stride, uint32 mask, const Visitor& visit) noexcept
{
    const Sample minimum = GetRetained(point, cells, stride, mask);
    const Sample maximum = GetRetained({point.X + stride, point.Z + stride}, cells, stride, mask);
    const Sample east = GetRetained({point.X + stride, point.Z}, cells, stride, mask);
    const Sample south = GetRetained({point.X, point.Z + stride}, cells, stride, mask);
    return visit(minimum, maximum, east) == true && visit(minimum, south, maximum) == true;
}

[[nodiscard]] float64 GetArea(Sample a, Sample b, float64 x, float64 z) noexcept
{
    return (static_cast<float64>(b.Z) - a.Z) * (x - a.X) - (static_cast<float64>(b.X) - a.X) * (z - a.Z);
}

struct Surface final
{
    uint32 Cells;
    BorrowedView<const TerrainVertex> Vertices;

    [[nodiscard]] float64 GetHeight(Sample point) const noexcept
    {
        return static_cast<float64>(Vertices[GetIndex(point, Cells)].PositionAnchor.Y);
    }

    [[nodiscard]] float64 GetFineHeight(uint32 twiceX, uint32 twiceZ) const noexcept
    {
        // Both odd coordinates identify the midpoint of the canonical (0,0)-(1,1) diagonal.
        return (GetHeight({twiceX / 2, twiceZ / 2}) + GetHeight({(twiceX + 1) / 2, (twiceZ + 1) / 2})) * 0.5;
    }
};

// The canonical triangulation has grid lines x, z and x-z integral. A retained
// edge direction in stride units is axial, (1,1), (1,-1), (2,1) or (1,2), up
// to sign. Its intersections with those lines lie on the half-cell lattice.
// Thus these samples include every common-overlay vertex, even inside both edges.
[[nodiscard]] float64 MeasureTriangle(const Surface& surface, Sample a, Sample b, Sample c, uint32 step) noexcept
{
    const float64 area = GetArea(a, b, c.X, c.Z);
    if (area == 0)
    {
        return 0;
    }
    LUDUS_ASSERT(area > 0);
    const uint32 minX = HALF_STEPS * math::Min(a.X, math::Min(b.X, c.X));
    const uint32 minZ = HALF_STEPS * math::Min(a.Z, math::Min(b.Z, c.Z));
    const uint32 maxX = HALF_STEPS * math::Max(a.X, math::Max(b.X, c.X));
    const uint32 maxZ = HALF_STEPS * math::Max(a.Z, math::Max(b.Z, c.Z));
    const float64 heightA = surface.GetHeight(a);
    const float64 heightB = surface.GetHeight(b);
    const float64 heightC = surface.GetHeight(c);
    float64 error = 0;
    for (uint32 z = minZ; z <= maxZ; z += step)
    {
        for (uint32 x = minX; x <= maxX; x += step)
        {
            const float64 weightA = GetArea(b, c, x * 0.5, z * 0.5);
            const float64 weightB = GetArea(c, a, x * 0.5, z * 0.5);
            const float64 weightC = area - weightA - weightB;
            if (weightA >= 0 && weightB >= 0 && weightC >= 0)
            {
                const float64 height = (weightA * heightA + weightB * heightB + weightC * heightC) / area;
                error = math::Max(error, math::Abs(height - surface.GetFineHeight(x, z)));
            }
        }
    }
    return error;
}

[[nodiscard]] float64 MeasureLevel(const Surface& surface, uint32 stride) noexcept
{
    float64 error = 0;
    for (uint32 z = 0; z < surface.Cells; z += stride)
    {
        for (uint32 x = 0; x < surface.Cells; x += stride)
        {
            // Only bits touching this cell can alter its triangles. At most four
            // local combinations cover all 16 patterns for a patch.
            uint32 touched = 0;
            if (surface.Cells % (2 * stride) == 0)
            {
                touched |= z == 0 ? TERRAIN_STITCH_NORTH : 0;
                touched |= z + stride == surface.Cells ? TERRAIN_STITCH_SOUTH : 0;
                touched |= x == 0 ? TERRAIN_STITCH_WEST : 0;
                touched |= x + stride == surface.Cells ? TERRAIN_STITCH_EAST : 0;
            }
            uint32 mask = touched;
            for (;;)
            {
                if (stride > 1 || mask != 0)
                {
                    const auto measure = [&](Sample a, Sample b, Sample c) noexcept {
                        error = math::Max(error, MeasureTriangle(surface, a, b, c, mask == 0 ? HALF_STEPS : 1));
                        return true;
                    };
                    static_cast<void>(VisitCell({x, z}, surface.Cells, stride, mask, measure));
                }
                if (mask == 0)
                {
                    break;
                }
                mask = (mask - 1) & touched;
            }
        }
    }
    return error;
}
} // namespace

TerrainRenderStatus TryMeasureTerrainLodPatch(uint32 cells,
                                              BorrowedView<const TerrainVertex> vertices,
                                              float32 quantizationMetres,
                                              TerrainLodPatch& outPatch) noexcept
{
    if (cells == 0 || cells > MAX_TERRAIN_RENDER_PATCH_CELLS || cells % 2 != 0 ||
        math::IsFinite(quantizationMetres) == false || quantizationMetres < 0)
    {
        return TerrainRenderStatus::InvalidArgument;
    }
    if (vertices.IsValid() == false || vertices.GetSize() != usize{cells + 1} * (cells + 1))
    {
        return TerrainRenderStatus::InvalidStorage;
    }
    TerrainLodPatch patch;
    patch.Cells = cells;
    patch.BoundsAnchor = math::EmptyAabb3();
    for (const TerrainVertex& vertex : vertices)
    {
        const math::Vector3 point = vertex.PositionAnchor;
        if (math::IsFinite(point) == false ||
            static_cast<float64>(math::Abs(point.Y)) > MAX_TERRAIN_ANCHOR_OFFSET_METRES)
        {
            return TerrainRenderStatus::CoordinateOutOfRange;
        }
        patch.BoundsAnchor = math::Merge(patch.BoundsAnchor, math::Aabb3{point, point});
    }
    const float64 amplitude =
        static_cast<float64>(math::Max(math::Abs(patch.BoundsAnchor.Min.Y), math::Abs(patch.BoundsAnchor.Max.Y)));
    patch.FinestErrorMetres = static_cast<float64>(quantizationMetres) * (1 + FLOAT_ROUNDING) +
                              amplitude * FLOAT_ROUNDING + OVERLAY_ROUNDING_METRES;
    float64 envelope = patch.FinestErrorMetres;
    for (uint32 level = 0; cells % (1U << level) == 0; ++level)
    {
        envelope = math::Max(envelope, patch.FinestErrorMetres + MeasureLevel({cells, vertices}, 1U << level));
        patch.ErrorsMetres[level] = envelope;
    }
    outPatch = patch;
    return TerrainRenderStatus::Success;
}

bool TerrainLodHierarchy::appendPattern(uint32 stride,
                                        uint32 mask,
                                        BorrowedView<const uint8> holes,
                                        Range& outRange) noexcept
{
    const usize first = mIndices.GetSize();
    const auto emit = [&](Sample a, Sample b, Sample c) noexcept {
        const StaticArray<uint16, TRIANGLE_CORNERS> triangle{static_cast<uint16>(GetIndex(a, mCells)),
                                                             static_cast<uint16>(GetIndex(b, mCells)),
                                                             static_cast<uint16>(GetIndex(c, mCells))};
        return triangle[0] == triangle[1] || triangle[1] == triangle[2] || triangle[2] == triangle[0] ||
               mIndices.TryAddRange({triangle.GetData(), triangle.GetSize()}) == true;
    };
    for (uint32 z = 0; z < mCells; z += stride)
    {
        for (uint32 x = 0; x < mCells; x += stride)
        {
            if (holes.IsEmpty() == false && holes[z * mCells + x] != 0)
            {
                continue;
            }
            if (VisitCell({x, z}, mCells, stride, mask, emit) == false)
            {
                return false;
            }
        }
    }
    outRange = {first, static_cast<uint32>(mIndices.GetSize() - first)};
    // A stitched strip can have an odd triangle count. Keep every upload and
    // subrange start word-aligned without including padding in the draw.
    return mIndices.GetSize() % 2 == 0 || mIndices.TryAdd(uint16{0}) == true;
}

TerrainRenderStatus TerrainLodHierarchy::TryBuild(uint32 patchesX,
                                                  BorrowedView<const TerrainLodPatch> patches,
                                                  BorrowedView<const uint8> holes) noexcept
{
    if (patches.IsValid() == false || patches.IsEmpty() == true || patchesX == 0 || patches.GetSize() % patchesX != 0 ||
        patches.GetSize() > ~uint32{0} || holes.IsValid() == false)
    {
        return TerrainRenderStatus::InvalidStorage;
    }
    TerrainLodHierarchy next;
    next.mWidth = patchesX;
    next.mCells = patches[0].Cells;
    if (next.mCells == 0 || next.mCells > MAX_TERRAIN_RENDER_PATCH_CELLS || next.mCells % 2 != 0)
    {
        return TerrainRenderStatus::InvalidArgument;
    }
    const usize cellCount = usize{next.mCells} * next.mCells;
    usize totalCells = 0;
    if (TryMultiply(cellCount, patches.GetSize(), totalCells) == false ||
        (holes.IsEmpty() == false && holes.GetSize() != totalCells))
    {
        return TerrainRenderStatus::InvalidStorage;
    }
    if (next.mPatches.TryResize(patches.GetSize()) == false ||
        next.mDraws.TryEnsureCapacity(patches.GetSize()) == false ||
        next.mVisible.TryEnsureCapacity(patches.GetSize()) == false)
    {
        return TerrainRenderStatus::AllocationFailed;
    }
    while (next.mCells % (2U << next.mLastLevel) == 0)
    {
        ++next.mLastLevel;
    }
    for (uint32 level = 0; level <= next.mLastLevel; ++level)
    {
        const uint32 masks = level == next.mLastLevel ? 1 : TERRAIN_STITCH_PATTERNS;
        for (uint32 mask = 0; mask < masks; ++mask)
        {
            if (next.appendPattern(1U << level, mask, {}, next.mPatterns[level][mask]) == false)
            {
                return TerrainRenderStatus::AllocationFailed;
            }
        }
    }
    for (usize i = 0; i < patches.GetSize(); ++i)
    {
        const TerrainLodPatch& measured = patches[i];
        if (measured.Cells != next.mCells || math::IsFinite(measured.BoundsAnchor) == false ||
            math::IsEmpty(measured.BoundsAnchor) == true || math::IsFinite(measured.FinestErrorMetres) == false ||
            measured.FinestErrorMetres < 0)
        {
            return TerrainRenderStatus::InvalidArgument;
        }
        float64 previous = measured.FinestErrorMetres;
        for (uint32 level = 0; level <= next.mLastLevel; ++level)
        {
            const float64 error = measured.ErrorsMetres[level];
            if (math::IsFinite(error) == false || error < previous)
            {
                return TerrainRenderStatus::InvalidArgument;
            }
            previous = error;
        }
        Patch& patch = next.mPatches[i];
        patch.Surface = measured;
        if (holes.IsEmpty() == false)
        {
            const BorrowedView<const uint8> mask{holes.GetDataOrNull() + i * cellCount, cellCount};
            for (const uint8 hole : mask)
            {
                if (hole > 1)
                {
                    return TerrainRenderStatus::InvalidArgument;
                }
                patch.HasHoles = patch.HasHoles == true || hole == 1;
            }
            if (patch.HasHoles == true && next.appendPattern(1, 0, mask, patch.Opening) == false)
            {
                return TerrainRenderStatus::AllocationFailed;
            }
        }
    }
    if (next.appendNode(0, 0, patchesX, static_cast<uint32>(patches.GetSize() / patchesX)) == false)
    {
        return TerrainRenderStatus::AllocationFailed;
    }
    *this = Move(next);
    return TerrainRenderStatus::Success;
}
} // namespace ludus::graphics::terrain
