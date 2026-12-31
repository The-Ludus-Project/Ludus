// Thanks to J. Andreas Bærentzen and Henrik Aanæs, "Signed Distance Computation Using the Angle Weighted Pseudonormal",
// IEEE Transactions on Visualization and Computer Graphics 11(3), 2005, pp. 243-253,
// https://doi.org/10.1109/TVCG.2005.49. Their pseudonormal, the sum of the normals of every face at the closest point,
// each weighted by the angle it takes there, gives the sign of the distance here. They prove the sign for closed
// meshes; the open edges inside the lids and lips use their one face instead. The faces are found by position, not
// through shared vertices: closed lips are two sheets that touch, and the faces of only one of them can point the wrong
// way.

#include "internal/human_clearance.h"

#include "internal/human_appearance_model.h"
#include "internal/human_body_model.h"

#include <ludus/foundation/math/scalar.hpp>

namespace ludus::content::procedural::human
{
using foundation::Array;
using namespace foundation::math;

bool TryPrepareSkin(const Array<Triangle>& triangles, const Array<Vector3d>& skin, Array<SkinFace>& outFaces) noexcept
{
    outFaces.Clear();
    for (const Triangle& triangle : triangles)
    {
        SkinFace face;
        face.Normal = ComputeNormal(skin, triangle);
        const float64 length = Length(face.Normal);
        // A collapsed triangle has no side; its neighbours cover the same points.
        if (length == 0)
        {
            continue;
        }
        face.Normal = face.Normal * (1 / length);
        for (usize corner = 0; corner < CORNERS; ++corner)
        {
            face.Points[corner] = skin[triangle[corner]];
            face.Angles[corner] = ComputeCornerAngle(skin, triangle, corner);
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
/// Closest points nearer to each other than this are one point of the skin. Far above the rounding of positions in
/// metres and far below any detail of a person.
constexpr float64 SAME_POINT_METRES = 1e-6;

/// The closest skin point found so far, or the closest one of a face.
struct ClosestPoint final
{
    float64 Distance = MAX_COORDINATE_METRES;
    Vector3d Point;
    /// Normals of the faces there, weighted by the angle each takes around the point.
    Vector3d Normal;
};

// The plane when the projection falls inside every edge, else the closest edge or corner.
ClosestPoint FindClosestPoint(const SkinFace& face, Vector3d query) noexcept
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
        const Vector3d point = query - (face.Normal * Dot(query - face.Points[0], face.Normal));
        return {Distance(query, point), point, face.Normal * (2 * kPi)};
    }
    ClosestPoint closest;
    for (usize corner = 0; corner < CORNERS; ++corner)
    {
        const usize next = (corner + 1) % CORNERS;
        const Vector3d start = face.Points[corner];
        const Vector3d edge = face.Points[next] - start;
        const float64 square = Dot(edge, edge);
        const float64 fraction = square > 0 ? Dot(query - start, edge) / square : 0;
        ClosestPoint candidate;
        float64 angle = kPi;
        if (fraction <= 0)
        {
            candidate.Point = start;
            angle = face.Angles[corner];
        }
        else if (fraction >= 1)
        {
            candidate.Point = face.Points[next];
            angle = face.Angles[next];
        }
        else
        {
            candidate.Point = start + (edge * fraction);
        }
        candidate.Distance = Distance(query, candidate.Point);
        candidate.Normal = face.Normal * angle;
        if (candidate.Distance < closest.Distance)
        {
            closest = candidate;
        }
    }
    return closest;
}
} // namespace

float64 MeasureSkinDistance(const Array<SkinFace>& faces, Vector3d query) noexcept
{
    ClosestPoint closest;
    for (const SkinFace& face : faces)
    {
        if (Distance(query, face.Center) - face.Radius > closest.Distance + SAME_POINT_METRES)
        {
            continue;
        }
        const ClosestPoint candidate = FindClosestPoint(face, query);
        if (Distance(candidate.Point, closest.Point) <= SAME_POINT_METRES)
        {
            closest.Normal = closest.Normal + candidate.Normal;
            closest.Distance = Min(closest.Distance, candidate.Distance);
        }
        else if (candidate.Distance < closest.Distance)
        {
            closest = candidate;
        }
    }
    return Dot(query - closest.Point, closest.Normal) < 0 ? -closest.Distance : closest.Distance;
}
} // namespace ludus::content::procedural::human
