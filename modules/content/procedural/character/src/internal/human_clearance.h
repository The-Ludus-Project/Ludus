#pragma once

#include "human_mesh.h"

namespace ludus::content::procedural::human
{
/// Vertex groups weld UV splits for the signed-distance query.
struct SkinTopology final
{
    const foundation::Array<Triangle>& Triangles;
    const foundation::Array<uint32>& Groups;
};

/// A skin triangle prepared for distance queries.
struct SkinFace final
{
    StaticArray<Vector3d, CORNERS> Points{};
    Vector3d Normal;
    /// Pseudonormals of the edge from each corner to the next.
    StaticArray<Vector3d, CORNERS> EdgeNormals{};
    StaticArray<Vector3d, CORNERS> VertexNormals{};
    /// Bounding sphere.
    Vector3d Center;
    float64 Radius = 0;
};

/// The face across each edge, or NO_INDEX at an open edge.
using FaceNeighbors = StaticArray<uint32, CORNERS>;

bool TryFindNeighbors(const SkinTopology& subject, foundation::Array<FaceNeighbors>& outNeighbors) noexcept;
bool TryPrepareSkin(const SkinTopology& subject,
                    const foundation::Array<FaceNeighbors>& neighbors,
                    const foundation::Array<Vector3d>& skin,
                    foundation::Array<SkinFace>& outFaces) noexcept;
float64 MeasureSkinDistance(const foundation::Array<SkinFace>& faces, Vector3d query) noexcept;
} // namespace ludus::content::procedural::human
