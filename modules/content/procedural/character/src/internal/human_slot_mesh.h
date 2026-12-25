#pragma once

#include "human_appearance_model.h"

#include <ludus/foundation/base/core.h>

// The byte encoding and assembly of slot meshes, shared by the H3 appearance and H4 hair products.
// Contract: docs/architecture/human-character-generation.md#h3-surfaces.

namespace ludus::content::procedural::human
{
inline constexpr usize FLOATS_PER_POSITION = 3;
inline constexpr usize FLOATS_PER_UV = 2;

/// A validated slot mesh inside a product.
struct MeshSpan final
{
    Vector3d Origin;
    uint32 VertexCount = 0;
    uint32 TriangleCount = 0;
    /// Vertices, then triangles. Borrows the product.
    Input Bytes;
};

/// Append a vertex; false on allocation failure.
bool TryAppendVertex(Vector3d position, Vector3d normal, TextureCoordinate uv, HumanSlotMesh& inoutMesh) noexcept;
/// Append a triangle; false on allocation failure.
bool TryAppendTriangle(uint32 a, uint32 b, uint32 c, HumanSlotMesh& inoutMesh) noexcept;
/// Write the origin, counts, interleaved vertices and indices.
void WriteMesh(const HumanSlotMesh& mesh, GenerationByteWriter& inoutWriter) noexcept;
/// Validate WriteMesh bytes of product at the reader's position and advance past them. False for a mesh over a limit,
/// a truncated mesh, a value that is not finite or an index past the vertices.
bool TryReadMeshSpan(Input product,
                     usize vertexLimit,
                     usize triangleLimit,
                     GenerationByteReader& inoutReader,
                     MeshSpan& outMesh) noexcept;
/// Copy a validated span into an empty mesh; false on allocation failure.
bool TryDecodeMesh(const MeshSpan& span, HumanSlotMesh& outMesh) noexcept;
} // namespace ludus::content::procedural::human
