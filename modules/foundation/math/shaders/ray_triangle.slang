#pragma once
#include "math.slang"

// Where a ray from a point meets a triangle, and how far a point lies from one: a port of FoundationMath's
// ludus/foundation/math/ray_triangle.hpp with the same operations and arithmetic order.
// tests/sdk_consumer/random_parity_corpus.h compares it with the CPU reference. Finiteness is read from the bits
// (IsFiniteBits), which Metal fast math keeps.

/// Find where the ray origin + t direction, t > 0, meets the triangle (position0, position1, position2). Points on an
/// edge or vertex count as inside. outDistance is the ray parameter t, in units of direction's length;
/// outBarycentric holds the weights of position1 (x) and position2 (y), as GetSurfaceHit takes them. Returns false,
/// with zero outputs, for a degenerate triangle, a direction parallel to the plane or not finite, a plane at or behind
/// the origin, a nonfinite intermediate or a point outside the triangle.
bool TryIntersectRayTriangle(float3 origin,
                             float3 direction,
                             float3 position0,
                             float3 position1,
                             float3 position2,
                             out float outDistance,
                             out float2 outBarycentric)
{
    outDistance = 0;
    outBarycentric = float2(0);
    float3 edge1 = position1 - position0;
    float3 edge2 = position2 - position0;
    float3 normal = cross(edge1, edge2);
    float normalLengthSquared = dot(normal, normal);
    float denominator = dot(normal, direction);
    // Both comparisons are false for NaN, so a nonfinite normal or direction is rejected here.
    if ((normalLengthSquared > 0) == false || (denominator > 0 || denominator < 0) == false)
        return false;
    float distance = dot(normal, position0 - origin) / denominator;
    if (IsFiniteBits(distance) == false || (distance > 0) == false)
        return false;
    float3 offset = origin + direction * distance - position0;
    float2 barycentric =
        float2(dot(normal, cross(offset, edge2)), dot(normal, cross(edge1, offset))) / normalLengthSquared;
    if (IsFiniteBits(barycentric.x) == false || IsFiniteBits(barycentric.y) == false || any(barycentric < 0) == true ||
        barycentric.x + barycentric.y > 1)
        return false;
    outDistance = distance;
    outBarycentric = barycentric;
    return true;
}
/// The offset from the origin to the nearest point of the segment from begin to end. A zero-length segment is its begin
/// point.
float3 ComputeSegmentOffset(float3 begin, float3 end)
{
    float3 edge = end - begin;
    float lengthSquared = dot(edge, edge);
    float along = lengthSquared > 0 ? saturate(-dot(begin, edge) / lengthSquared) : 0;
    return begin + edge * along;
}
/// The offset from point to the nearest point of the triangle (position0, position1, position2), so that its length is
/// their distance. Evaluated relative to point: the rounding error grows with the triangle's extent around point, not
/// with point's distance from the world origin. A degenerate triangle is its three segments. The inputs must be finite.
float3 ComputeTriangleOffset(float3 point, float3 position0, float3 position1, float3 position2)
{
    float3 offset0 = position0 - point;
    float3 offset1 = position1 - point;
    float3 offset2 = position2 - point;
    float3 nearest = ComputeSegmentOffset(offset0, offset1);
    float3 candidate = ComputeSegmentOffset(offset1, offset2);
    if (dot(candidate, candidate) < dot(nearest, nearest))
        nearest = candidate;
    candidate = ComputeSegmentOffset(offset2, offset0);
    if (dot(candidate, candidate) < dot(nearest, nearest))
        nearest = candidate;
    // The projection of point onto the plane is nearer still when it lies inside every edge.
    float3 normal = cross(offset1 - offset0, offset2 - offset0);
    float normalLengthSquared = dot(normal, normal);
    if (normalLengthSquared > 0 && dot(normal, cross(offset0, offset1)) >= 0 &&
        dot(normal, cross(offset1, offset2)) >= 0 && dot(normal, cross(offset2, offset0)) >= 0)
    {
        candidate = normal * (dot(normal, offset0) / normalLengthSquared);
        if (dot(candidate, candidate) < dot(nearest, nearest))
            nearest = candidate;
    }
    return nearest;
}
