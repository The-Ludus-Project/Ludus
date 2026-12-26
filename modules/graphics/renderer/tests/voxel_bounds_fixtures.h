#pragma once

#include <ludus/content/voxel/voxel_cook.h>
#include <ludus/content/voxel/voxel_grid.h>
#include <ludus/content/voxel_format/luvox.h>
#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>

/// @file
/// Shared deterministic fixtures for Voxel V3 (#3787): Sparse courtyard (256x128x256),
/// Dense lattice control (128x64x128), and matching camera/bounce ray descriptions.
namespace ludus::graphics::renderer::testing
{
using namespace foundation;
namespace voxel = content::voxel;

inline constexpr uint32 SPARSE_VOXEL_SIZE_X = 256;
inline constexpr uint32 SPARSE_VOXEL_SIZE_Y = 128;
inline constexpr uint32 SPARSE_VOXEL_SIZE_Z = 256;
inline constexpr uint32 DENSE_VOXEL_SIZE_X = 128;
inline constexpr uint32 DENSE_VOXEL_SIZE_Y = 64;
inline constexpr uint32 DENSE_VOXEL_SIZE_Z = 128;
inline constexpr uint32 VOXEL_BENCH_CELL_MICROMETRES = 250000;
inline constexpr float64 VOXEL_BENCH_CELL_METRES = 0.25;

/// Pinhole camera basis matching the GPU benchmark shader (position and axes in cell units).
struct VoxelBenchmarkCamera final
{
    math::Vector3d OriginCell{};
    math::Vector3d Forward{};
    math::Vector3d Right{};
    math::Vector3d Up{};
    float64 HalfTanFov = 0.5773502691896257; // tan(30 degrees)
    float64 MaxDistanceCell = 512.0;
};

LUDUS_INLINE void SetVoxelBox(voxel::VoxelGrid& inoutGrid,
                              uint32 minX,
                              uint32 maxX,
                              uint32 minY,
                              uint32 maxY,
                              uint32 minZ,
                              uint32 maxZ,
                              uint16 material) noexcept
{
    for (uint32 z = minZ; z < maxZ; ++z)
    {
        for (uint32 y = minY; y < maxY; ++y)
        {
            for (uint32 x = minX; x < maxX; ++x)
            {
                inoutGrid.Cells[voxel::GetVoxelCellIndex(inoutGrid, x, y, z)] = material;
            }
        }
    }
}

LUDUS_INLINE bool
TryInitGrid(uint32 sizeX, uint32 sizeY, uint32 sizeZ, uint16 paletteCount, voxel::VoxelGrid& outGrid) noexcept
{
    voxel::VoxelGrid grid{};
    grid.SizeX = sizeX;
    grid.SizeY = sizeY;
    grid.SizeZ = sizeZ;
    grid.CellSizeMicrometres = VOXEL_BENCH_CELL_MICROMETRES;
    const usize cellCount = static_cast<usize>(sizeX) * static_cast<usize>(sizeY) * static_cast<usize>(sizeZ);
    if (grid.Cells.TryResize(cellCount) == false || grid.Palette.TryResize(paletteCount) == false)
    {
        return false;
    }
    for (usize i = 0; i < cellCount; ++i)
    {
        grid.Cells[i] = 0;
    }
    constexpr StaticArray<StaticArray<uint8, 3>, 4> COLORS{{
        {{148, 144, 136}},
        {{182, 128, 86}},
        {{92, 138, 168}},
        {{214, 196, 142}},
    }};
    for (usize i = 0; i < paletteCount; ++i)
    {
        const StaticArray<uint8, 3>& rgb = COLORS[i % COLORS.GetSize()];
        grid.Palette[i] = {rgb[0], rgb[1], rgb[2], 220, 0, 0.0F};
    }
    outGrid = Move(grid);
    return true;
}

/// Build the pre-declared Sparse courtyard fixture (256x128x256, long empty spans across chunks).
LUDUS_INLINE bool TryBuildSparseCourtyardGrid(voxel::VoxelGrid& outGrid) noexcept
{
    voxel::VoxelGrid grid;
    if (TryInitGrid(SPARSE_VOXEL_SIZE_X, SPARSE_VOXEL_SIZE_Y, SPARSE_VOXEL_SIZE_Z, 4, grid) == false)
    {
        return false;
    }
    // Ground slab.
    SetVoxelBox(grid, 0, SPARSE_VOXEL_SIZE_X, 0, 2, 0, SPARSE_VOXEL_SIZE_Z, 1);
    // Perimeter walls with large open bays.
    constexpr uint32 WALL_THICKNESS = 2;
    constexpr uint32 WALL_HEIGHT = 64;
    SetVoxelBox(grid, 0, SPARSE_VOXEL_SIZE_X, 2, WALL_HEIGHT, 0, WALL_THICKNESS, 1);
    SetVoxelBox(grid,
                0,
                SPARSE_VOXEL_SIZE_X,
                2,
                WALL_HEIGHT,
                SPARSE_VOXEL_SIZE_Z - WALL_THICKNESS,
                SPARSE_VOXEL_SIZE_Z,
                1);
    SetVoxelBox(grid, 0, WALL_THICKNESS, 2, WALL_HEIGHT, WALL_THICKNESS, SPARSE_VOXEL_SIZE_Z - WALL_THICKNESS, 1);
    SetVoxelBox(grid,
                SPARSE_VOXEL_SIZE_X - WALL_THICKNESS,
                SPARSE_VOXEL_SIZE_X,
                2,
                WALL_HEIGHT,
                WALL_THICKNESS,
                SPARSE_VOXEL_SIZE_Z - WALL_THICKNESS,
                1);
    // Carve wide arched bays along the four outer walls.
    constexpr uint32 BAY_OFFSET = 36;
    constexpr uint32 BAY_STRIDE = 48;
    constexpr uint32 BAY_WIDTH = 28;
    constexpr uint32 BAY_HEIGHT = 38;
    for (uint32 offset = BAY_OFFSET; offset + BAY_WIDTH < SPARSE_VOXEL_SIZE_X; offset += BAY_STRIDE)
    {
        SetVoxelBox(grid, offset, offset + BAY_WIDTH, 2, BAY_HEIGHT, 0, WALL_THICKNESS, 0);
        SetVoxelBox(grid,
                    offset,
                    offset + BAY_WIDTH,
                    2,
                    BAY_HEIGHT,
                    SPARSE_VOXEL_SIZE_Z - WALL_THICKNESS,
                    SPARSE_VOXEL_SIZE_Z,
                    0);
        SetVoxelBox(grid, 0, WALL_THICKNESS, 2, BAY_HEIGHT, offset, offset + BAY_WIDTH, 0);
        SetVoxelBox(grid,
                    SPARSE_VOXEL_SIZE_X - WALL_THICKNESS,
                    SPARSE_VOXEL_SIZE_X,
                    2,
                    BAY_HEIGHT,
                    offset,
                    offset + BAY_WIDTH,
                    0);
    }
    // 4x4 colonnade of slender pillars spanning large empty courtyards.
    constexpr uint32 PILLAR_START = 48;
    constexpr uint32 PILLAR_STRIDE = 52;
    constexpr uint32 PILLAR_WIDTH = 4;
    constexpr uint32 PILLAR_HEIGHT = 72;
    for (uint32 pz = PILLAR_START; pz < SPARSE_VOXEL_SIZE_Z - PILLAR_WIDTH; pz += PILLAR_STRIDE)
    {
        for (uint32 px = PILLAR_START; px < SPARSE_VOXEL_SIZE_X - PILLAR_WIDTH; px += PILLAR_STRIDE)
        {
            SetVoxelBox(grid, px, px + PILLAR_WIDTH, 2, PILLAR_HEIGHT, pz, pz + PILLAR_WIDTH, 2);
            // Capital accent cap.
            SetVoxelBox(grid,
                        px - 1,
                        px + PILLAR_WIDTH + 1,
                        PILLAR_HEIGHT - 2,
                        PILLAR_HEIGHT,
                        pz - 1,
                        pz + PILLAR_WIDTH + 1,
                        4);
        }
    }
    // Two elevated cross-bridges leaving huge empty spans above and below.
    SetVoxelBox(grid, 2, SPARSE_VOXEL_SIZE_X - 2, 36, 38, 100, 108, 3);
    SetVoxelBox(grid, 100, 108, 36, 38, 2, SPARSE_VOXEL_SIZE_Z - 2, 3);
    // Corner hollow tower with roof overhang and open doorway.
    constexpr uint32 TOWER_MIN_X = 188;
    constexpr uint32 TOWER_MAX_X = 236;
    constexpr uint32 TOWER_MIN_Z = 188;
    constexpr uint32 TOWER_MAX_Z = 236;
    constexpr uint32 TOWER_HEIGHT = 104;
    SetVoxelBox(grid, TOWER_MIN_X, TOWER_MAX_X, 2, TOWER_HEIGHT, TOWER_MIN_Z, TOWER_MIN_Z + 2, 2);
    SetVoxelBox(grid, TOWER_MIN_X, TOWER_MAX_X, 2, TOWER_HEIGHT, TOWER_MAX_Z - 2, TOWER_MAX_Z, 2);
    SetVoxelBox(grid, TOWER_MIN_X, TOWER_MIN_X + 2, 2, TOWER_HEIGHT, TOWER_MIN_Z + 2, TOWER_MAX_Z - 2, 2);
    SetVoxelBox(grid, TOWER_MAX_X - 2, TOWER_MAX_X, 2, TOWER_HEIGHT, TOWER_MIN_Z + 2, TOWER_MAX_Z - 2, 2);
    SetVoxelBox(grid,
                TOWER_MIN_X - 2,
                TOWER_MAX_X + 2,
                TOWER_HEIGHT,
                TOWER_HEIGHT + 3,
                TOWER_MIN_Z - 2,
                TOWER_MAX_Z + 2,
                4);
    SetVoxelBox(grid, TOWER_MIN_X + 14, TOWER_MAX_X - 14, 2, 26, TOWER_MIN_Z, TOWER_MIN_Z + 2, 0);
    // Narrow 1-cell fins along the central courtyard for grazing rays and cell-level detail.
    for (uint32 i = 0; i < 6; ++i)
    {
        const uint32 base = 64 + i * 24;
        grid.Cells[voxel::GetVoxelCellIndex(grid, base, 14, 128)] = 4;
        grid.Cells[voxel::GetVoxelCellIndex(grid, base + 1, 15, 128)] = 4;
        grid.Cells[voxel::GetVoxelCellIndex(grid, base, 16, 129)] = 4;
    }
    outGrid = Move(grid);
    return true;
}

/// Build the pre-declared Dense lattice control (128x64x128, mixed blocks with 1-3 cell gaps).
LUDUS_INLINE bool TryBuildDenseLatticeGrid(voxel::VoxelGrid& outGrid) noexcept
{
    voxel::VoxelGrid grid;
    if (TryInitGrid(DENSE_VOXEL_SIZE_X, DENSE_VOXEL_SIZE_Y, DENSE_VOXEL_SIZE_Z, 4, grid) == false)
    {
        return false;
    }
    for (uint32 z = 0; z < DENSE_VOXEL_SIZE_Z; ++z)
    {
        for (uint32 y = 0; y < DENSE_VOXEL_SIZE_Y; ++y)
        {
            for (uint32 x = 0; x < DENSE_VOXEL_SIZE_X; ++x)
            {
                const uint32 mx = (x + (z / 4)) % 4;
                const uint32 my = (y + (x / 4)) % 4;
                const uint32 mz = (z + (y / 4)) % 4;
                const bool isRib = (mx == 0 && my == 0) || (my == 0 && mz == 0) || (mx == 0 && mz == 0);
                const bool isScatter = ((x * 73U + y * 151U + z * 283U) % 19U) == 0;
                if (isRib == true || isScatter == true)
                {
                    const uint16 material = static_cast<uint16>(((x / 8 + y / 8 + z / 8) % 4) + 1);
                    grid.Cells[voxel::GetVoxelCellIndex(grid, x, y, z)] = material;
                }
            }
        }
    }
    outGrid = Move(grid);
    return true;
}

LUDUS_INLINE math::Vector3d NormalizeBenchmarkVector(math::Vector3d value) noexcept
{
    const float64 length = math::Length(value);
    return length > 0.0 ? value * (1.0 / length) : math::Vector3d{};
}

LUDUS_INLINE VoxelBenchmarkCamera MakeBenchmarkCamera(bool isSparse) noexcept
{
    const math::Vector3d origin =
        isSparse == true ? math::Vector3d{14.0, 92.0, 14.0} : math::Vector3d{-12.0, 54.0, -12.0};
    const math::Vector3d target =
        isSparse == true ? math::Vector3d{148.0, 26.0, 148.0} : math::Vector3d{64.0, 24.0, 64.0};
    const math::Vector3d forward = NormalizeBenchmarkVector(target - origin);
    const math::Vector3d worldUp{0.0, 1.0, 0.0};
    const math::Vector3d right = NormalizeBenchmarkVector(math::Cross(forward, worldUp));
    const math::Vector3d up = math::Cross(right, forward);
    return {origin, forward, right, up, 0.5773502691896257, 512.0};
}

LUDUS_INLINE math::Vector3d MakePrimaryRayDirection(const VoxelBenchmarkCamera& camera,
                                                    uint32 pixelX,
                                                    uint32 pixelY,
                                                    uint32 width,
                                                    uint32 height) noexcept
{
    const float64 u = ((static_cast<float64>(pixelX) + 0.5) / static_cast<float64>(width)) * 2.0 - 1.0;
    const float64 v = 1.0 - ((static_cast<float64>(pixelY) + 0.5) / static_cast<float64>(height)) * 2.0;
    return NormalizeBenchmarkVector(camera.Forward + camera.Right * (u * camera.HalfTanFov) +
                                    camera.Up * (v * camera.HalfTanFov));
}

LUDUS_INLINE math::Vector3d MakeSecondaryRayDirection(uint32 pixelX, uint32 pixelY, math::Vector3d normal) noexcept
{
    uint32 hash = (pixelX * 1973U + pixelY * 9277U + 26699U);
    hash ^= hash >> 16;
    hash *= 0x7feb352dU;
    hash ^= hash >> 15;
    hash *= 0x846ca68bU;
    hash ^= hash >> 16;
    const float64 u1 = static_cast<float64>(hash & 0xFFFFU) / 65536.0;
    const float64 u2 = static_cast<float64>((hash >> 16) & 0xFFFFU) / 65536.0;
    constexpr float64 TWO_PI = 6.283185307179586;
    const float64 phi = TWO_PI * u1;
    const float64 radius = math::Sqrt(u2);
    const float64 zLocal = math::Sqrt(math::Max(0.0, 1.0 - u2));
    const float64 xLocal = radius * math::Cos(phi);
    const float64 yLocal = radius * math::Sin(phi);
    const math::Vector3d helper =
        math::Abs(normal.X) < 0.5 ? math::Vector3d{1.0, 0.0, 0.0} : math::Vector3d{0.0, 1.0, 0.0};
    const math::Vector3d tangent = NormalizeBenchmarkVector(math::Cross(helper, normal));
    const math::Vector3d bitangent = math::Cross(normal, tangent);
    return NormalizeBenchmarkVector(tangent * xLocal + bitangent * yLocal + normal * zLocal);
}
} // namespace ludus::graphics::renderer::testing
