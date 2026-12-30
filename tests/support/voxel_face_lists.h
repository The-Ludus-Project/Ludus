#pragma once

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/containers/sort.hpp>
#include <ludus/foundation/containers/static_array.hpp>

#include <ludus/content/voxel/voxel_mesh.h>
#include <ludus/content/voxel/voxel_surface.h>

#include <catch2/catch_test_macros.hpp>

/// Faces of voxel draw meshes in an order that does not depend on how a mesh stores them.
namespace ludus::content::voxel::tests
{
/// Position, normal and texture coordinate of a face's six corners, in winding order.
inline constexpr usize FACE_VALUES = usize{VOXEL_FACE_INDEX_COUNT} * 8;
using FaceValues = foundation::StaticArray<foundation::float32, FACE_VALUES>;

/// Sorted faces of one mesh. Fails the test for an index or an attribute array of the wrong size.
inline foundation::Array<FaceValues> ListFaces(const VoxelMaterialMesh& mesh)
{
    REQUIRE(mesh.NormalGrid.GetSize() == mesh.PositionGrid.GetSize());
    REQUIRE(mesh.Uv.GetSize() == mesh.PositionGrid.GetSize());
    REQUIRE(mesh.Indices.GetSize() % VOXEL_FACE_INDEX_COUNT == 0);
    foundation::Array<FaceValues> faces;
    REQUIRE(faces.TryResize(mesh.Indices.GetSize() / VOXEL_FACE_INDEX_COUNT) == true);
    for (usize face = 0; face < faces.GetSize(); ++face)
    {
        usize value = 0;
        for (usize corner = 0; corner < VOXEL_FACE_INDEX_COUNT; ++corner)
        {
            const uint32 vertex = mesh.Indices[face * VOXEL_FACE_INDEX_COUNT + corner];
            REQUIRE(vertex < mesh.PositionGrid.GetSize());
            const foundation::math::Vector3 position = mesh.PositionGrid[vertex];
            const foundation::math::Vector3 normal = mesh.NormalGrid[vertex];
            const foundation::math::Vector2 uv = mesh.Uv[vertex];
            for (const foundation::float32 element :
                 {position.X, position.Y, position.Z, normal.X, normal.Y, normal.Z, uv.X, uv.Y})
            {
                faces[face][value] = element;
                ++value;
            }
        }
    }
    const auto isBefore = [](const FaceValues& left, const FaceValues& right) noexcept -> bool {
        for (usize value = 0; value < FACE_VALUES; ++value)
        {
            if (left[value] != right[value])
            {
                return left[value] < right[value];
            }
        }
        return false;
    };
    foundation::Sort(faces.GetData(), faces.GetSize(), isBefore);
    return faces;
}

/// Require that `actual` draws exactly the faces of a fresh gather over `chunks`, material by material.
inline void RequireSameFaces(foundation::BorrowedView<const VoxelMaterialMesh> actual,
                             const VoxelChunkMeshCache& chunks)
{
    foundation::Array<VoxelMaterialMesh> expected;
    REQUIRE(TryBuildVoxelMaterialMeshes(chunks, expected) == true);
    usize drawnCount = 0;
    for (const VoxelMaterialMesh& mesh : actual)
    {
        drawnCount += mesh.Indices.IsEmpty() == true ? 0U : 1U;
    }
    REQUIRE(drawnCount == expected.GetSize());
    for (const VoxelMaterialMesh& mesh : expected)
    {
        const VoxelMaterialMesh* matchOrNull = nullptr;
        for (const VoxelMaterialMesh& candidate : actual)
        {
            matchOrNull = candidate.Material == mesh.Material ? &candidate : matchOrNull;
        }
        INFO("material " << mesh.Material);
        REQUIRE(matchOrNull != nullptr);
        const foundation::Array<FaceValues> faces = ListFaces(*matchOrNull);
        const foundation::Array<FaceValues> expectedFaces = ListFaces(mesh);
        REQUIRE(faces.GetSize() == expectedFaces.GetSize());
        usize differentValues = 0;
        for (usize face = 0; face < faces.GetSize(); ++face)
        {
            for (usize value = 0; value < FACE_VALUES; ++value)
            {
                differentValues += faces[face][value] == expectedFaces[face][value] ? 0U : 1U;
            }
        }
        REQUIRE(differentValues == 0);
    }
}
} // namespace ludus::content::voxel::tests
