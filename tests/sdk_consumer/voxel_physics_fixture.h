#pragma once

#include <ludus/foundation/base/core.h>

#include <ludus/content/voxel/voxel_edit.h>
#include <ludus/content/voxel/voxel_grid.h>

/// Voxel course shared by the GameplayPhysics tests and the installed SDK consumer: three chunks along X with a floor,
/// a one-cell step that ends before a wall, and chunk seams at cells 16 and 32.
namespace voxel_physics_fixture
{
using namespace ludus::foundation;
namespace voxel = ludus::content::voxel;

constexpr uint32 CELL_MICROMETRES = 250000;
constexpr float64 CELL_METRES = 0.25;
constexpr uint32 SIZE_X = 48;
constexpr uint32 SIZE_Y = 16;
constexpr uint32 SIZE_Z = 16;
constexpr uint32 FLOOR_CELLS = 2;
constexpr float64 FLOOR_METRES = FLOOR_CELLS * CELL_METRES;
constexpr uint32 STEP_FIRST_X = 24;
constexpr uint32 WALL_FIRST_X = 40;
constexpr uint32 WALL_CELLS = 10;
constexpr uint16 FLOOR_MATERIAL = 1;
constexpr uint16 STEP_MATERIAL = 2;
constexpr uint16 WALL_MATERIAL = 3;

inline void FillCells(voxel::VoxelGrid& inoutGrid, const voxel::VoxelCellBox& box, uint16 material) noexcept
{
    for (uint32 z = box.Minimum.Z; z <= box.Maximum.Z; ++z)
    {
        for (uint32 y = box.Minimum.Y; y <= box.Maximum.Y; ++y)
        {
            for (uint32 x = box.Minimum.X; x <= box.Maximum.X; ++x)
            {
                inoutGrid.Cells[voxel::GetVoxelCellIndex(inoutGrid, x, y, z)] = material;
            }
        }
    }
}

inline bool MakeCourse(voxel::VoxelGrid& outGrid) noexcept
{
    voxel::VoxelGrid grid;
    grid.SizeX = SIZE_X;
    grid.SizeY = SIZE_Y;
    grid.SizeZ = SIZE_Z;
    grid.CellSizeMicrometres = CELL_MICROMETRES;
    if (grid.Palette.TryResize(WALL_MATERIAL) == false ||
        grid.Cells.TryResize(usize{SIZE_X} * SIZE_Y * SIZE_Z, uint16{0}) == false)
    {
        return false;
    }
    grid.Palette[FLOOR_MATERIAL - 1] = { .Red = 118, .Green = 132, .Blue = 104 };
    grid.Palette[STEP_MATERIAL - 1] = { .Red = 196, .Green = 178, .Blue = 140 };
    grid.Palette[WALL_MATERIAL - 1] = { .Red = 150, .Green = 84, .Blue = 66 };
    FillCells(grid,
              { .Minimum = {}, .Maximum = { .X = SIZE_X - 1, .Y = FLOOR_CELLS - 1, .Z = SIZE_Z - 1 } },
              FLOOR_MATERIAL);
    FillCells(grid,
              {
                  .Minimum = { .X = STEP_FIRST_X, .Y = FLOOR_CELLS },
                  .Maximum = { .X = WALL_FIRST_X - 1, .Y = FLOOR_CELLS, .Z = SIZE_Z - 1 },
              },
              STEP_MATERIAL);
    FillCells(grid,
              {
                  .Minimum = { .X = WALL_FIRST_X, .Y = FLOOR_CELLS },
                  .Maximum = { .X = WALL_FIRST_X, .Y = WALL_CELLS - 1, .Z = SIZE_Z - 1 },
              },
              WALL_MATERIAL);
    outGrid = Move(grid);
    return true;
}
} // namespace voxel_physics_fixture
