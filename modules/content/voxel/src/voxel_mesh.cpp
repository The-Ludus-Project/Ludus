#include <ludus/content/voxel/voxel_mesh.h>

#include <ludus/foundation/containers/sort.hpp>
#include <ludus/foundation/containers/static_array.hpp>

#include "internal/voxel_detail.h"

namespace ludus::content::voxel
{
namespace
{
using detail::AXIS_COUNT;
using foundation::int32;
using foundation::StaticArray;
using foundation::math::Vector2;
using foundation::math::Vector3;
using Step = StaticArray<int32, AXIS_COUNT>;

constexpr usize AXIS_X = 0;
constexpr usize AXIS_Y = 1;
constexpr usize AXIS_Z = 2;
/// Faces of a cell.
constexpr usize FACE_COUNT = 6;
/// Lattice points along one edge of a chunk face plane.
constexpr usize PLANE_EDGE_CORNERS = voxel_format::CHUNK_EDGE_CELLS + 1;
/// Lattice points of one chunk face plane.
constexpr usize PLANE_CORNERS = PLANE_EDGE_CORNERS * PLANE_EDGE_CORNERS;
/// Lattice point without a vertex yet.
constexpr uint32 NO_VERTEX = ~uint32{0};

/// Orientation of one cell face. Right × Up = Normal, so corners taken as (0,0), (1,0), (1,1), (0,1) along
/// (Right, Up) run counter-clockwise seen from outside.
struct FaceBasis final
{
    Step Normal;
    Step Right;
    Step Up;
    /// Axis of Normal, then the two axes of the face plane.
    usize NormalAxis;
    usize FirstPlaneAxis;
    usize SecondPlaneAxis;
};

/// Faces in VoxelFace order: -X, +X, -Y, +Y, -Z, +Z. Side faces keep +Y up.
constexpr StaticArray<FaceBasis, FACE_COUNT> FACES = {{
    FaceBasis{{{-1, 0, 0}}, {{0, 0, 1}}, {{0, 1, 0}}, AXIS_X, AXIS_Y, AXIS_Z},
    FaceBasis{{{1, 0, 0}}, {{0, 0, -1}}, {{0, 1, 0}}, AXIS_X, AXIS_Y, AXIS_Z},
    FaceBasis{{{0, -1, 0}}, {{1, 0, 0}}, {{0, 0, 1}}, AXIS_Y, AXIS_X, AXIS_Z},
    FaceBasis{{{0, 1, 0}}, {{1, 0, 0}}, {{0, 0, -1}}, AXIS_Y, AXIS_X, AXIS_Z},
    FaceBasis{{{0, 0, -1}}, {{-1, 0, 0}}, {{0, 1, 0}}, AXIS_Z, AXIS_X, AXIS_Y},
    FaceBasis{{{0, 0, 1}}, {{1, 0, 0}}, {{0, 1, 0}}, AXIS_Z, AXIS_X, AXIS_Y},
}};

/// Corner offsets along (Right, Up) in counter-clockwise order.
constexpr StaticArray<StaticArray<int32, 2>, VOXEL_FACE_CORNER_COUNT> CORNER_STEPS = {{
    {{0, 0}},
    {{1, 0}},
    {{1, 1}},
    {{0, 1}},
}};
/// The face's two triangles as corner numbers.
constexpr StaticArray<uint32, VOXEL_FACE_INDEX_COUNT> TRIANGLE_CORNERS = {{0, 1, 2, 0, 2, 3}};

/// An exposed face before its indices are grouped by material.
struct ExposedFace final
{
    StaticArray<uint32, VOXEL_FACE_CORNER_COUNT> Vertices;
    uint16 Material;
};

/// Palette index of the cell one step from `cell`, or EMPTY_CELL outside the grid.
[[nodiscard]] uint16 GetNeighbourCell(const VoxelGrid& grid, const Step& cell, const Step& step) noexcept
{
    // A step below zero wraps to a coordinate above every grid extent, which GetVoxelCell reads as empty.
    return GetVoxelCell(grid,
                        static_cast<uint32>(cell[AXIS_X] + step[AXIS_X]),
                        static_cast<uint32>(cell[AXIS_Y] + step[AXIS_Y]),
                        static_cast<uint32>(cell[AXIS_Z] + step[AXIS_Z]));
}

[[nodiscard]] constexpr int32 Dot(const Step& left, const Step& right) noexcept
{
    return left[AXIS_X] * right[AXIS_X] + left[AXIS_Y] * right[AXIS_Y] + left[AXIS_Z] * right[AXIS_Z];
}

[[nodiscard]] Vector3 ToVector(const Step& step) noexcept
{
    return Vector3{static_cast<float32>(step[AXIS_X]),
                   static_cast<float32>(step[AXIS_Y]),
                   static_cast<float32>(step[AXIS_Z])};
}

/// Corner `corner` of a cell's face, on the cell lattice.
[[nodiscard]] Step GetFaceCorner(const Step& cell, const FaceBasis& face, usize corner) noexcept
{
    Step position{};
    for (usize axis = 0; axis < AXIS_COUNT; ++axis)
    {
        const int32 right = face.Right[axis];
        const int32 up = face.Up[axis];
        // Start at the plane corner from which Right and Up both point into the face.
        position[axis] = cell[axis] + (face.Normal[axis] > 0 ? 1 : 0) + (right < 0 ? 1 : 0) + (up < 0 ? 1 : 0) +
                         CORNER_STEPS[corner][0] * right + CORNER_STEPS[corner][1] * up;
    }
    return position;
}
} // namespace

VoxelChunkCoordinate GetVoxelChunkCounts(const VoxelGrid& grid) noexcept
{
    return VoxelChunkCoordinate
    {
        .X = voxel_format::GetCoveringCount(grid.SizeX, voxel_format::CHUNK_EDGE_CELLS),
        .Y = voxel_format::GetCoveringCount(grid.SizeY, voxel_format::CHUNK_EDGE_CELLS),
        .Z = voxel_format::GetCoveringCount(grid.SizeZ, voxel_format::CHUNK_EDGE_CELLS),
    };
}

VoxelResult
TryBuildVoxelChunkMesh(const VoxelGrid& grid, const VoxelChunkCoordinate& chunk, VoxelChunkMesh& outMesh) noexcept
{
    const VoxelChunkCoordinate counts = GetVoxelChunkCounts(grid);
    if (chunk.X >= counts.X || chunk.Y >= counts.Y || chunk.Z >= counts.Z)
    {
        return detail::MakeFailure(VoxelStatus::InvalidArgument, "chunk");
    }
    constexpr int32 EDGE = static_cast<int32>(voxel_format::CHUNK_EDGE_CELLS);
    const Step minimum = {
        {static_cast<int32>(chunk.X) * EDGE, static_cast<int32>(chunk.Y) * EDGE, static_cast<int32>(chunk.Z) * EDGE}};
    const Step size = {
        {static_cast<int32>(grid.SizeX), static_cast<int32>(grid.SizeY), static_cast<int32>(grid.SizeZ)}};
    Step maximum{};
    for (usize axis = 0; axis < AXIS_COUNT; ++axis)
    {
        const int32 end = minimum[axis] + EDGE;
        maximum[axis] = end < size[axis] ? end : size[axis];
    }

    VoxelChunkMesh mesh;
    foundation::Array<ExposedFace> faces;
    StaticArray<uint32, PLANE_CORNERS> planeVertices{};
    for (const FaceBasis& face : FACES)
    {
        // Visit the chunk one face plane at a time, so coplanar faces share corners through one small table.
        for (int32 slice = minimum[face.NormalAxis]; slice < maximum[face.NormalAxis]; ++slice)
        {
            for (uint32& vertex : planeVertices)
            {
                vertex = NO_VERTEX;
            }
            for (int32 second = minimum[face.SecondPlaneAxis]; second < maximum[face.SecondPlaneAxis]; ++second)
            {
                for (int32 first = minimum[face.FirstPlaneAxis]; first < maximum[face.FirstPlaneAxis]; ++first)
                {
                    Step cell{};
                    cell[face.NormalAxis] = slice;
                    cell[face.FirstPlaneAxis] = first;
                    cell[face.SecondPlaneAxis] = second;
                    const uint16 material = GetNeighbourCell(grid, cell, Step{});
                    if (material == voxel_format::EMPTY_CELL ||
                        GetNeighbourCell(grid, cell, face.Normal) != voxel_format::EMPTY_CELL)
                    {
                        continue;
                    }
                    ExposedFace exposed{};
                    exposed.Material = material;
                    for (usize corner = 0; corner < VOXEL_FACE_CORNER_COUNT; ++corner)
                    {
                        const Step position = GetFaceCorner(cell, face, corner);
                        const usize column =
                            static_cast<usize>(position[face.FirstPlaneAxis] - minimum[face.FirstPlaneAxis]);
                        const usize row =
                            static_cast<usize>(position[face.SecondPlaneAxis] - minimum[face.SecondPlaneAxis]);
                        uint32& vertex = planeVertices[row * PLANE_EDGE_CORNERS + column];
                        if (vertex == NO_VERTEX)
                        {
                            vertex = static_cast<uint32>(mesh.Vertices.GetSize());
                            const VoxelMeshVertex added
                            {
                                .PositionGrid = ToVector(position),
                                .NormalGrid = ToVector(face.Normal),
                                .Uv = Vector2{static_cast<float32>(Dot(position, face.Right)),
                                              static_cast<float32>(-Dot(position, face.Up))},
                            };
                            if (mesh.Vertices.TryAdd(added) == false)
                            {
                                return detail::MakeFailure(VoxelStatus::AllocationFailed, "vertices");
                            }
                        }
                        exposed.Vertices[corner] = vertex;
                    }
                    if (faces.TryAdd(exposed) == false)
                    {
                        return detail::MakeFailure(VoxelStatus::AllocationFailed, "faces");
                    }
                }
            }
        }
    }

    // Group faces by material, keeping the visiting order within each group.
    const usize faceCount = faces.GetSize();
    foundation::Array<uint32> order;
    if (order.TryResize(faceCount) == false ||
        mesh.Indices.TryEnsureCapacity(faceCount * VOXEL_FACE_INDEX_COUNT) == false)
    {
        return detail::MakeFailure(VoxelStatus::AllocationFailed, "indices");
    }
    for (usize i = 0; i < faceCount; ++i)
    {
        order[i] = static_cast<uint32>(i);
    }
    foundation::Sort(order.GetData(), faceCount, [&faces](uint32 left, uint32 right) noexcept {
        const uint16 leftMaterial = faces[left].Material;
        const uint16 rightMaterial = faces[right].Material;
        return leftMaterial != rightMaterial ? leftMaterial < rightMaterial : left < right;
    });
    for (const uint32 index : order)
    {
        const ExposedFace& exposed = faces[index];
        if (mesh.Sections.IsEmpty() == true || mesh.Sections[mesh.Sections.GetSize() - 1].Material != exposed.Material)
        {
            const VoxelMeshSection section
            {
                .Material = exposed.Material,
                .FirstIndex = static_cast<uint32>(mesh.Indices.GetSize()),
                .IndexCount = 0,
            };
            if (mesh.Sections.TryAdd(section) == false)
            {
                return detail::MakeFailure(VoxelStatus::AllocationFailed, "sections");
            }
        }
        for (const uint32 corner : TRIANGLE_CORNERS)
        {
            if (mesh.Indices.TryAdd(exposed.Vertices[corner]) == false)
            {
                return detail::MakeFailure(VoxelStatus::AllocationFailed, "indices");
            }
        }
        mesh.Sections[mesh.Sections.GetSize() - 1].IndexCount += VOXEL_FACE_INDEX_COUNT;
    }

    outMesh.Vertices.Swap(mesh.Vertices);
    outMesh.Indices.Swap(mesh.Indices);
    outMesh.Sections.Swap(mesh.Sections);
    return VoxelResult{};
}
} // namespace ludus::content::voxel
