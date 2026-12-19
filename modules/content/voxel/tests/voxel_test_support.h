#pragma once

// Shared fixtures for the ContentVoxel tests.

#include <ludus/foundation/base/byte_order.hpp>
#include <ludus/foundation/containers/array.hpp>

#include <ludus/content/voxel/voxel_grid.h>

#include <string_view>

namespace ludus::content::voxel::testing
{
/// A recognizable grid that a failed operation must leave untouched.
inline VoxelGrid MakeSentinelGrid()
{
    VoxelGrid grid;
    grid.SizeX = 3;
    grid.SizeY = 1;
    grid.SizeZ = 1;
    grid.CellSizeMicrometres = 42;
    grid.Palette.Add(VoxelMaterial{ .Red = 7, .Green = 8, .Blue = 9 });
    grid.Cells.Add(1);
    grid.Cells.Add(0);
    grid.Cells.Add(1);
    return grid;
}

/// Whether `grid` still equals MakeSentinelGrid().
inline bool IsSentinelGrid(const VoxelGrid& grid)
{
    const VoxelGrid sentinel = MakeSentinelGrid();
    return grid.SizeX == sentinel.SizeX && grid.SizeY == sentinel.SizeY && grid.SizeZ == sentinel.SizeZ &&
           grid.CellSizeMicrometres == sentinel.CellSizeMicrometres && grid.Palette == sentinel.Palette &&
           grid.Cells == sentinel.Cells;
}

/// Whether two grids hold the same size, cell size, palette and cells.
inline bool AreGridsEqual(const VoxelGrid& left, const VoxelGrid& right)
{
    return left.SizeX == right.SizeX && left.SizeY == right.SizeY && left.SizeZ == right.SizeZ &&
           left.CellSizeMicrometres == right.CellSizeMicrometres && left.Palette == right.Palette &&
           left.Cells == right.Cells;
}

/// An empty grid of the given size with `paletteCount` gray entries.
// NOLINTBEGIN(bugprone-easily-swappable-parameters): X, Y and Z extents in axis order.
inline VoxelGrid MakeGrid(foundation::uint32 sizeX,
                          foundation::uint32 sizeY,
                          foundation::uint32 sizeZ,
                          foundation::usize paletteCount = 4)
// NOLINTEND(bugprone-easily-swappable-parameters)
{
    VoxelGrid grid;
    grid.SizeX = sizeX;
    grid.SizeY = sizeY;
    grid.SizeZ = sizeZ;
    grid.CellSizeMicrometres = 100000;
    for (foundation::usize i = 0; i < paletteCount; ++i)
    {
        const foundation::uint8 shade = static_cast<foundation::uint8>(i * 16);
        grid.Palette.Add(VoxelMaterial{ .Red = shade, .Green = shade, .Blue = shade });
    }
    grid.Cells.Resize(foundation::usize{sizeX} * sizeY * sizeZ, foundation::uint16{0});
    return grid;
}

/// Set one cell of a grid built by MakeGrid.
inline void SetCell(VoxelGrid& inoutGrid,
                    foundation::uint32 x,
                    foundation::uint32 y,
                    foundation::uint32 z,
                    foundation::uint16 material)
{
    inoutGrid.Cells[GetVoxelCellIndex(inoutGrid, x, y, z)] = material;
}

/// Borrow a byte array.
inline foundation::BorrowedView<const foundation::uint8> View(const foundation::Array<foundation::uint8>& bytes)
{
    return foundation::BorrowedView<const foundation::uint8>(bytes.GetData(), bytes.GetSize());
}

/// Little-endian test byte writer.
inline void AppendUint32(foundation::Array<foundation::uint8>& inoutBytes, foundation::uint32 value)
{
    for (foundation::usize i = 0; i < sizeof(value); ++i)
    {
        inoutBytes.Add(static_cast<foundation::uint8>(value >> (i * 8)));
    }
}

/// Composes MagicaVoxel files chunk by chunk for importer tests.
class VoxFileBuilder final
{
public:
    /// Append a chunk with the given content and no children.
    VoxFileBuilder& AddChunk(std::string_view id, const foundation::Array<foundation::uint8>& content)
    {
        for (const char character : id)
        {
            mChildren.Add(static_cast<foundation::uint8>(character));
        }
        AppendUint32(mChildren, static_cast<foundation::uint32>(content.GetSize()));
        AppendUint32(mChildren, 0);
        mChildren.AddRange(View(content));
        return *this;
    }
    /// Append a SIZE chunk.
    VoxFileBuilder& AddSize(foundation::uint32 x, foundation::uint32 y, foundation::uint32 z)
    {
        foundation::Array<foundation::uint8> content;
        AppendUint32(content, x);
        AppendUint32(content, y);
        AppendUint32(content, z);
        return AddChunk("SIZE", content);
    }
    /// Append an XYZI chunk from (x, y, z, index) quadruples.
    VoxFileBuilder& AddVoxels(const foundation::Array<foundation::Array<foundation::uint8>>& voxels)
    {
        foundation::Array<foundation::uint8> content;
        AppendUint32(content, static_cast<foundation::uint32>(voxels.GetSize()));
        for (const foundation::Array<foundation::uint8>& voxel : voxels)
        {
            content.AddRange(View(voxel));
        }
        return AddChunk("XYZI", content);
    }
    /// Append an RGBA chunk whose entry i is (i, 2i, 3i, 255) modulo 256.
    VoxFileBuilder& AddPalette()
    {
        foundation::Array<foundation::uint8> content;
        for (foundation::uint32 i = 0; i < 256; ++i)
        {
            content.Add(static_cast<foundation::uint8>(i));
            content.Add(static_cast<foundation::uint8>(2 * i));
            content.Add(static_cast<foundation::uint8>(3 * i));
            content.Add(255);
        }
        return AddChunk("RGBA", content);
    }
    /// The complete file: header, MAIN and the appended children.
    [[nodiscard]] foundation::Array<foundation::uint8> Build(foundation::uint32 version = 150) const
    {
        foundation::Array<foundation::uint8> bytes = {'V', 'O', 'X', ' '};
        AppendUint32(bytes, version);
        bytes.AddRange(View(foundation::Array<foundation::uint8>{'M', 'A', 'I', 'N'}));
        AppendUint32(bytes, 0);
        AppendUint32(bytes, static_cast<foundation::uint32>(mChildren.GetSize()));
        bytes.AddRange(View(mChildren));
        return bytes;
    }

private:
    foundation::Array<foundation::uint8> mChildren;
};

} // namespace ludus::content::voxel::testing
