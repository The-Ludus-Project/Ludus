// Thanks to J. Andreas Bærentzen and Henrik Aanæs, "Signed Distance Computation Using the Angle Weighted Pseudonormal",
// IEEE Transactions on Visualization and Computer Graphics 11(3), 2005, pp. 243-253,
// https://doi.org/10.1109/TVCG.2005.49. Their pseudonormals (the face normal, the sum of an edge's two face normals and
// the angle-weighted sum at a vertex) give the sign of the distance to the closest skin feature here. They prove the
// sign for closed meshes; the open edges inside the lids and lips use their one face instead.

#include "internal/human_clearance.h"

#include "internal/human_appearance_model.h"
#include "internal/human_body_model.h"

#include <ludus/foundation/math/scalar.hpp>

namespace ludus::content::procedural::human
{
using foundation::Array;
using namespace foundation::math;

bool TryFindNeighbors(const SkinTopology& subject, Array<FaceNeighbors>& outNeighbors) noexcept
{
    if (outNeighbors.TryResize(subject.Triangles.GetSize(), FaceNeighbors{{NO_INDEX, NO_INDEX, NO_INDEX}}) == false)
    {
        return false;
    }
    const auto getGroup = [&subject](usize face, usize corner) noexcept -> uint32 {
        return subject.Groups[subject.Triangles[face][corner % CORNERS]];
    };
    for (usize face = 0; face < subject.Triangles.GetSize(); ++face)
    {
        for (usize edge = 0; edge < CORNERS; ++edge)
        {
            for (usize other = 0; other < face * CORNERS && outNeighbors[face][edge] == NO_INDEX; ++other)
            {
                const usize otherFace = other / CORNERS;
                const usize otherEdge = other % CORNERS;
                // Two faces with the same winding cross a shared edge in opposite directions.
                if (outNeighbors[otherFace][otherEdge] == NO_INDEX &&
                    getGroup(otherFace, otherEdge) == getGroup(face, edge + 1) &&
                    getGroup(otherFace, otherEdge + 1) == getGroup(face, edge))
                {
                    outNeighbors[face][edge] = static_cast<uint32>(otherFace);
                    outNeighbors[otherFace][otherEdge] = static_cast<uint32>(face);
                }
            }
        }
    }
    return true;
}

bool TryPrepareSkin(const SkinTopology& subject,
                    const Array<FaceNeighbors>& neighbors,
                    const Array<Vector3d>& skin,
                    Array<SkinFace>& outFaces) noexcept
{
    const usize count = subject.Triangles.GetSize();
    Array<Vector3d> normals;
    Array<Vector3d> vertexNormals;
    if (normals.TryResize(count) == false || vertexNormals.TryResize(skin.GetSize()) == false)
    {
        return false;
    }
    for (usize i = 0; i < count; ++i)
    {
        const Triangle& triangle = subject.Triangles[i];
        normals[i] = ComputeNormal(skin, triangle);
        const float64 length = Length(normals[i]);
        if (length > 0)
        {
            normals[i] = normals[i] * (1 / length);
        }
        for (usize corner = 0; corner < CORNERS; ++corner)
        {
            Vector3d& total = vertexNormals[subject.Groups[triangle[corner]]];
            total = total + (normals[i] * ComputeCornerAngle(skin, triangle, corner));
        }
    }
    outFaces.Clear();
    for (usize i = 0; i < count; ++i)
    {
        // A collapsed triangle has no side; its neighbours cover the same points.
        if (Length(normals[i]) == 0)
        {
            continue;
        }
        const Triangle& triangle = subject.Triangles[i];
        SkinFace face;
        face.Normal = normals[i];
        for (usize corner = 0; corner < CORNERS; ++corner)
        {
            face.Points[corner] = skin[triangle[corner]];
            face.VertexNormals[corner] = vertexNormals[subject.Groups[triangle[corner]]];
            const uint32 neighbor = neighbors[i][corner];
            face.EdgeNormals[corner] = neighbor == NO_INDEX ? normals[i] : normals[i] + normals[neighbor];
            face.Center = face.Center + (face.Points[corner] * (1.0 / static_cast<float64>(CORNERS)));
        }
        for (const Vector3d& point : face.Points)
        {
            face.Radius = Max(face.Radius, Distance(face.Center, point));
        }
        if (outFaces.TryAdd(face) == false)
        {
            return false;
        }
    }
    return true;
}

namespace
{
constexpr usize NO_FEATURE = CORNERS;

/// The closest skin feature found so far.
struct ClosestFeature final
{
    float64 Distance = MAX_COORDINATE_METRES;
    Vector3d Point;
    Vector3d Normal;
};

void Consider(Vector3d query, Vector3d point, Vector3d normal, ClosestFeature& inoutClosest) noexcept
{
    const float64 distance = Distance(query, point);
    if (distance < inoutClosest.Distance)
    {
        inoutClosest = {distance, point, normal};
    }
}

// The plane when the projection falls inside every edge, else the closest edge or corner.
void VisitFace(const SkinFace& face, Vector3d query, ClosestFeature& inoutClosest) noexcept
{
    usize outside = NO_FEATURE;
    for (usize corner = 0; corner < CORNERS && outside == NO_FEATURE; ++corner)
    {
        const Vector3d start = face.Points[corner];
        const Vector3d edge = face.Points[(corner + 1) % CORNERS] - start;
        if (Dot(Cross(edge, query - start), face.Normal) < 0)
        {
            outside = corner;
        }
    }
    if (outside == NO_FEATURE)
    {
        const float64 height = Dot(query - face.Points[0], face.Normal);
        Consider(query, query - (face.Normal * height), face.Normal, inoutClosest);
        return;
    }
    for (usize corner = 0; corner < CORNERS; ++corner)
    {
        const usize next = (corner + 1) % CORNERS;
        const Vector3d start = face.Points[corner];
        const Vector3d edge = face.Points[next] - start;
        const float64 square = Dot(edge, edge);
        const float64 fraction = square > 0 ? Dot(query - start, edge) / square : 0;
        if (fraction <= 0)
        {
            Consider(query, start, face.VertexNormals[corner], inoutClosest);
        }
        else if (fraction >= 1)
        {
            Consider(query, face.Points[next], face.VertexNormals[next], inoutClosest);
        }
        else
        {
            Consider(query, start + (edge * fraction), face.EdgeNormals[corner], inoutClosest);
        }
    }
}

} // namespace

// Signed distance to the skin; negative under it.
float64 MeasureSkinDistance(const Array<SkinFace>& faces, Vector3d query) noexcept
{
    ClosestFeature closest;
    for (const SkinFace& face : faces)
    {
        if (Distance(query, face.Center) - face.Radius < closest.Distance)
        {
            VisitFace(face, query, closest);
        }
    }
    return Dot(query - closest.Point, closest.Normal) < 0 ? -closest.Distance : closest.Distance;
}

} // namespace ludus::content::procedural::human
